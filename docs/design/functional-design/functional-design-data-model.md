# 機能設計書: データモデル定義

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
複数レイヤーにまたがる基本型・エンティティの定義（構造体・列挙型とその制約）を定める。

親文書との境界は次のとおり:

- **本書に書く**: 特定の1レイヤーに閉じない値型・エンティティの定義
  （`Lba`/`Ino`等の基本型、`LogicalBlockAddress`/`FileExtent`/`EntityId`/
  `Timestamp`/`DescriptorTag`/`IcbTag`/`ParseFailure`/`Node`/`VolumeLayout`/
  `FileSystemHandle`/`RequestContext`等のエンティティ、ER図）
- **親文書に残す**: 親文書「分割方針」が親文書に残すとしたもの。各レイヤーのクラス
  詳細は各レイヤーのサブドキュメントへ、アルゴリズム設計は
  `functional-design-algorithms.md`、エラーハンドリングは
  `functional-design-error-handling.md`にある

---

## データモデル定義

### 基本型

```cpp
namespace rurifs {

// F-05: LBA 自体は 32 bit に収まるが、バイト換算 (lba * 2048) で桁あふれさせないため 64 bit 幅
using Lba          = std::uint64_t;   // 物理 LBA (2048 バイト単位)
using Ino          = std::uint64_t;   // FUSE inode 番号
using PartitionRef = std::uint16_t;   // Partition Reference Number
using EccBlockNo   = std::uint64_t;   // ECC ブロック番号 (= Lba / kLogicalBlocksPerEccBlock)

inline constexpr std::uint32_t kLogicalBlockSize          = 2048;       // BD の Logical Block Size
inline constexpr std::uint32_t kEccBlockSize              = 64 * 1024;  // F-08 / F-25
inline constexpr std::uint32_t kLogicalBlocksPerEccBlock  = kEccBlockSize / kLogicalBlockSize;  // 32
inline constexpr Ino           kRootIno                   = 1;          // FUSE_ROOT_ID
// 規則に合わない UniqueID を持つファイルへ振る、代わりの inode 番号の印 (F-09)
inline constexpr Ino           kSubstituteBit             = Ino{1} << 63;

// 読み出したバイト列の入れ物。BlockCache が保持する 1 ECC ブロック分の実体と、
// そこから写した内容の双方が同じ型になるようにする。レイヤーをまたいで
// 受け渡すため common に置く。
using ByteBuffer = std::vector<std::byte>;

// uid / gid が未設定であることを表す値。UDF は「所有者を
// 記録しない」を 0xFFFFFFFF で表す。0 (root) とは別の意味であり、出力では
// 所有者欄を `-` と書く。
inline constexpr std::uint32_t kUnsetOwnerId = 0xFFFFFFFFU;

// 1 ファイルのエクステント数の上限 (F-02 / F-25)。読み出しと書き込みの両方が使う
inline constexpr std::uint32_t kMaxExtentsPerFile = 65536;

} // namespace rurifs
```

**非メンバ関数一覧**（`ExtentKind`/`FileKind`/`FailureAction`/`ExtendedAttributeSpace`に
共通する`to_string()`ヘルパー、および`types.hpp`の判定関数）:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `to_string(ExtentKind)` | 変換したい列挙値 | 空でないASCII文字列。JSONの`extents[].kind`の値になる | 失敗しない |
| `to_string(FileKind)` | 変換したい列挙値 | 空でないASCII文字列。JSONの`kind`の値になる | 失敗しない |
| `to_string(ExtendedAttributeSpace)` | 変換したい列挙値 | 空でないASCII文字列。JSONの`space`の値になる | 失敗しない |
| `is_hole(ExtentKind)` | 判定したいエクステント種別 | 記録済み（`kRecorded`）でなければ`true`（`kNotRecorded`/`kNotAllocated`の双方を穴として報告する。F-02） | 失敗しない |

### エンティティ: LogicalBlockAddress / Extent

```cpp
// lb_addr。「どの partition の何番目の論理ブロックか」を表す。
// 物理 LBA へは PartitionMapper でのみ変換する。
struct LogicalBlockAddress {
    std::uint32_t logical_block_number = 0;
    PartitionRef  partition_reference_number = 0;
};

// 物理 LBA 上の連続領域。I/O の発行単位であり、長さはバイトではなく論理ブロック数で保持する
// (READ(10) が論理ブロック単位でしか発行できないため。UDF の Allocation Descriptor の長さが
//  バイト単位であることとは層が異なる)。
struct PhysicalExtent {
    Lba           start_lba = 0;
    std::uint64_t block_count = 0;
};

// Allocation Descriptor の解決結果。ファイル内オフセット順に並ぶ。
struct FileExtent {
    std::uint64_t        file_offset = 0;   // ファイル先頭からのバイトオフセット
    std::uint64_t        length = 0;        // バイト長 (末尾のみ Logical Block Size 未満でありうる)
    LogicalBlockAddress  location;
    ExtentKind           kind = ExtentKind::kRecorded;
};

enum class ExtentKind : std::uint8_t {
    kRecorded,        // 記録済み (Allocation Descriptor の種別 0)
    kNotRecorded,     // 割り付け済み・未記録 (type 1) → ゼロを返す
    kNotAllocated,    // 未割り付け (type 2) → ゼロを返す (疎ファイル)
    // type 3 (次の Allocation Descriptor 群) は AED 連鎖の継続指示であり FileExtent にはならない。
    // AllocationDescriptorReader が解決時に消費する。
};

// lseek(SEEK_HOLE / SEEK_DATA) における穴の判定 (F-02)。
// type 1 と type 2 の双方を穴として報告する。
constexpr bool is_hole(ExtentKind kind) noexcept {
    return kind != ExtentKind::kRecorded;
}
```

**制約**:
- `FileExtent` の列はファイル内オフセットの昇順に整列し、隙間・重なりを持たない
  (パース時に検証し、破綻していれば当該ファイルを `EIO` 扱いとする)
- ファイル本体の Allocation Descriptor の長さの総和は File Entry の Information Length と一致しなければならない。
  不一致は WARNING を記録し、Information Length を正とする。ファイル本体は、総和が Information Length に
  達した後ろに続く `kNotRecorded` のエクステント（ファイル後部）を除いた部分である。ファイル後部は照合しない
- **ファイル本体の最後の `FileExtent` を除き、`length` は Logical Block Size (2048) の整数倍である**
  読み出し時にこれを満たさない中間エクステントを検出した場合、
  descriptor の内容に従って読み出しを継続しつつ `ParseFailureLog` へ記録する

### エンティティ: EntityId / Timestamp / LvidState

ECMA-167 が定める共通のフィールド型。**ディスク上の値をそのまま保持し、
妥当性の判定はここでは行わない**。壊れた値も「壊れた値として記録できる」ことを優先する
(F-11: 可能な限り走査を継続する)。

```cpp
// regid (Entity Identifier)。32 バイト。
struct EntityId {
    static constexpr std::size_t kIdentifierSize = 23;
    static constexpr std::size_t kSuffixSize     = 8;

    std::uint8_t                              flags = 0;
    std::array<std::uint8_t, kIdentifierSize>  identifier{};
    std::array<std::uint8_t, kSuffixSize>      suffix{};

    // 表示用。末尾の空白と NUL を落とし、表示できないバイトは \xNN へ置き換える。
    // 戻り値は ASCII のみからなる
    [[nodiscard]] std::string identifier_string() const;
};

// timestamp。12 バイト。
struct Timestamp {
    std::uint16_t type_and_timezone = 0;
    std::int16_t  year = 0;
    std::uint8_t  month = 0;
    std::uint8_t  day = 0;
    std::uint8_t  hour = 0;
    std::uint8_t  minute = 0;
    std::uint8_t  second = 0;
    std::uint8_t  centiseconds = 0;
    std::uint8_t  hundreds_of_microseconds = 0;
    std::uint8_t  microseconds = 0;
};

// LVID の要約 (F-30)。
// LogicalVolumeIntegrityDescriptor そのものを持たないのは、ここで要るのが
// 「ボリュームの状態」だけであり、descriptor の生の並びではないためである
struct LvidState {
    Lba           location = 0;         // LVID を読んだ LBA。記録のときに同じ位置へ書く
    Timestamp     recording_time;
    std::uint32_t integrity_type = 0;   // 0 = open / 1 = close
    std::uint64_t next_unique_id = 0;
    std::uint32_t file_count = 0;
    std::uint32_t directory_count = 0;
    std::uint16_t minimum_read_revision = 0;    // LVID Implementation Use 由来
    std::uint16_t minimum_write_revision = 0;
    std::uint16_t maximum_write_revision = 0;
    // LVID Implementation Use の Implementation Identifier。Implementation Use が無ければゼロのまま。
    // Open のまま残した実装が rurifs かの判定に使う
    EntityId      implementation_id;
    // 記録できるかの判定に使う。マウントの最初の記録とアンマウントで LVID の partition ごとの表と Implementation Use を書き直すため
    std::uint32_t number_of_partitions = 0;     // LVID の Number of Partitions
    bool          has_implementation_use = false;  // Implementation Use が 46 バイト以上ある
};
```

**`EntityId` のメソッド一覧**（`types.cpp`）:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `identifier_string` | `public` | なし | `identifier`の末尾の空白（0x20）と NUL を落とし、表示できないバイト（0x20 未満と 0x7F 以上）を`\xNN`に置き換えた ASCII の文字列 | 失敗しない |
| `significant_length` | `-`（匿名名前空間） | `bytes`: 識別子のバイト列 | 末尾の空白と NUL を除いた長さ。すべてが空白か NUL なら 0 | 失敗しない |
| `is_padding` | `-`（匿名名前空間） | `value`: 1 バイト | NUL（0x00）か空白（0x20）なら`true` | 失敗しない |
| `is_printable` | `-`（匿名名前空間） | `value`: 1 バイト | 0x20 以上 0x7F 未満なら`true` | 失敗しない |
| `to_hex_escape` | `-`（匿名名前空間） | `value`: 1 バイト | `\x`と小文字 16 進 2 桁の文字列 | 失敗しない |

**設計上の要点**:
- `EntityId::identifier` / `suffix` は `std::uint8_t` の配列とする。`std::byte` にしないのは、
  ここが**文字列として表示される**フィールドであり、比較・変換の記述が素直になるため
- `identifier_string()` は表示専用であり、**同定には使わない**。
  実装依存の判定 (F-24 / F-30) は生のバイト列で行う
- UDF リビジョンの 3 値 (`minimum_read` / `minimum_write` / `maximum_write`) は
  LVID の Implementation Use 領域にある。F-11 の `lvid` 節が報告する

### エンティティ: DescriptorTag / IcbTag / IcbEntry

```cpp
// Descriptor Tag。全ての descriptor の先頭 16 バイト。
// DescriptorFactory::verify_tag() が検証に成功したときだけ生成する。
struct DescriptorTag {
    std::uint16_t identifier = 0;              // Tag Identifier
    std::uint16_t descriptor_version = 0;      // 2 (ECMA-167 2nd) / 3 (3rd)
    std::uint16_t serial_number = 0;           // Tag Serial Number
    std::uint16_t descriptor_crc = 0;          // Descriptor CRC
    std::uint16_t descriptor_crc_length = 0;   // CRC の対象バイト数
    std::uint32_t tag_location = 0;            // descriptor が置かれるべき Logical Block Number
};

// ICB Tag。File Entry / Extended File Entry の先頭にある。
struct IcbTag {
    std::uint32_t prior_recorded_number_of_direct_entries = 0;
    std::uint16_t strategy_type = 0;
    std::uint16_t strategy_parameter = 0;
    std::uint16_t maximum_number_of_entries = 0;
    std::uint8_t  file_type = 0;               // 4=ディレクトリ, 5=通常, 12=シンボリックリンク
    LogicalBlockAddress parent_icb;            // 親 ICB。ルート ICB は自分自身を指す
    std::uint16_t flags = 0;                   // ビット 0-2 が Allocation Descriptor の形式
};

// AllocationDescriptorReader::resolve() の入力。File Entry / Extended File Entry を
// 読み終えた呼び出し側 (DirectoryTreeBuilder) が組み立てる。
// AllocationDescriptorReader は ICB 自体を読まない (読むのは AED 連鎖の継続ブロックだけ)。
struct IcbEntry {
    PartitionRef  partition_reference_number = 0;  // short_ad の暗黙の partition
    std::uint16_t icb_flags = 0;                   // IcbTag::flags の下位 3 bit
    std::uint64_t information_length = 0;
    std::span<const std::byte> allocation_descriptors_or_embedded_data;
};
```

**制約**:
- `tag_location` は、descriptor が置かれるべき位置(次の箇条書きが定める期待値)と
  一致しなければならない。不一致は descriptor の移動・破損を示すため棄却する (F-07)
- `descriptor_version` が 2 / 3 以外の descriptor は棄却する
- Logical Block Address から物理 LBA への変換は `PartitionMapper` だけが行う
- **`tag_location` の期待値は、descriptor がボリューム構造(第3部)とファイル構造(第4部)の
  どちらに属するかで異なる**。ボリューム構造の descriptor
  (Primary Volume Descriptor・Partition Descriptor・Logical Volume Descriptor・
  Anchor Volume Descriptor Pointer・Logical Volume Integrity Descriptor 等)
  は**ボリューム基準の絶対な論理セクタ番号**を期待値とする。ファイル構造の descriptor
  (File Entry・Extended File Entry・File Identifier Descriptor・Allocation Extent Descriptor
  等、Tag Id 256〜266)は**その descriptor を記録する partition 内における Logical Block Number**
  (partition 相対)を期待値とする。Partition Starting Location が LBA 0 でない実機ディスクでは両者が異なる値になる
  (VRS・予約 VDS 領域が前方にある一般的な記録済みディスクの構成であり、実機で確認済み)。
  `VolumeProbe` はボリューム構造の descriptor を絶対 LBA で検証し、
  `PartitionMapper::resolve_metadata()`(内部の `read_metadata_file_icb()`)・
  `AllocationDescriptorReader`・`DirectoryTreeBuilder`・`read_icb_descriptor()` は
  ファイル構造の descriptor を partition 相対の Logical Block Number
  (`LogicalBlockAddress::logical_block_number`)で検証する

### エンティティ: ParseFailure

**位置づけ**: 「解析に失敗した descriptor があっても処理を継続し、失敗箇所を出力に含める」
(F-04 / F-07 / F-11) を成立させる記録の1件分。`ParseFailureLog`が保持する値型。
`ParseFailureLog`自体は「ParseFailureLog」節を参照。

```cpp
enum class FailureAction : std::uint8_t {
    kSkipped,     // 当該 descriptor を読み飛ばした
    kExcluded,    // ツリーから除外した(利用者から見えなくなる)
    kTruncated,   // 途中まで解決して打ち切った (F-02: AD 連鎖の上限など)
    kContinued,   // 記録のみ。読み出しは継続する
};

struct ParseFailure {
    LogicalBlockAddress        location;    // 失敗した descriptor の位置
    std::string_view           descriptor;  // "FileEntry" 等。静的文字列を指す
    ErrorCode                  error;       // 既定値を持たない。記録時に必ず与える
    FailureAction              action = FailureAction::kContinued;
    std::optional<std::string> path;        // 判明していればファイルパス
    std::string                detail;      // 英語。テキスト / JSON へそのまま出す
};
```

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `to_string(FailureAction)` | 変換したい列挙値 | 空でないASCII文字列 | 失敗しない |

**制約**:
- `descriptor` は静的文字列だけを指す。1 件ごとに文字列を確保しない

### ParseFailureLog

**説明**: 「解析に失敗した descriptor があっても処理を継続し、失敗箇所を出力に含める」
(F-04 / F-07 / F-11) を成立させる記録先。UDFレイヤーの解析器が出力引数として受け取る。

**責務**: 解析失敗（`ParseFailure`）を上限件数まで保持し、上限超過分は件数だけ数える (F-04)。

```cpp
class ParseFailureLog {
public:
    explicit ParseFailureLog(std::size_t max_entries);

    void record(ParseFailure failure);   // 上限に達した後は件数だけ数える
    [[nodiscard]] std::span<const ParseFailure> entries() const noexcept;
    [[nodiscard]] std::size_t total() const noexcept;   // 記録しなかった分を含む総数
    [[nodiscard]] bool empty() const noexcept;
    [[nodiscard]] bool truncated() const noexcept;      // total() > entries().size()

private:
    std::vector<ParseFailure> entries_;
    std::size_t               max_entries_;
    std::size_t               total_ = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `ParseFailureLog()`（コンストラクタ） | `public explicit` | `max_entries`: 保持する最大件数。0を与えると件数だけを数える | - | - |
| `record` | `public` | `failure`: 記録する1件 | なし（`void`）。上限に達した後は件数だけ数える | 失敗しない |
| `entries` | `public` | なし | 保持している失敗（記録順） | 失敗しない |
| `total` | `public` | なし | 記録しなかった分を含む総数 | 失敗しない |
| `empty` | `public` | なし | 1件も記録していなければ`true` | 失敗しない |
| `truncated` | `public` | なし | 上限超過で捨てた件数があれば`true`（`total() > entries().size()`） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `entries_` | `private` | 保持している失敗の一覧（記録順、`max_entries_`まで） |
| `max_entries_` | `private` | 保持する最大件数 |
| `total_` | `private` | 記録しなかった分を含む総数 |

**依存関係**: `ParseFailure`

**設計上の要点**:
- **件数に上限を設ける**。ディスク由来のデータは非信頼入力であり、破損したメディアを
  与えられると失敗が際限なく発生しうる。上限がないとメモリ枯渇を起こせる
- 上限を超えて捨てた分は `truncated()` で開示する。握り潰さない
- **書き込みはマウント時のツリー構築に限る**。F-08 によりマウント後の解析は発生しないため、
  スレッド安全にしない
- `total()` が 0 でないことが、`rurifs-dump` の終了ステータス 3 と JSON の
  `parse_failures` に対応する
  ([functional-design-dump-output.md](functional-design-dump-output.md))。
  `rurifs` 本体では WARNING ログへ出し、マウント自体は継続する (F-04)

### エンティティ: InodeAttr / DirEntry / FileContent

`FileKind` / `Timestamps` / `FileExtent` は `include/rurifs/common/types.hpp` に置く。
`rurifs-dump` の表示用ツリーが fs レイヤーへ依存せずに同じ値を扱えるようにするため
である (F-11)。以降の `InodeAttr` / `DirEntry` / `MetadataTree` /
`FileContent` は `include/rurifs/fs/metadata_tree.hpp` に置く（`Node`自体は
「Node」節を参照。メソッドを持つ実クラスのため独立見出しとする）。

```cpp
enum class FileKind : std::uint8_t {
    kDirectory, kRegular, kBlockDevice, kCharDevice,
    kFifo, kSocket, kSymlink, kUnsupported,
};

using FileTime = std::chrono::sys_time<std::chrono::microseconds>;

struct Timestamps {
    FileTime                access;      // st_atime
    FileTime                modify;      // st_mtime
    FileTime                attribute;   // st_ctime
    std::optional<FileTime> create;      // F-02 / F-16
    bool access_invalid = false;         // 欄が範囲外の値だった
    bool modify_invalid = false;
    bool attribute_invalid = false;
    bool create_invalid = false;
};
```

`Timestamps`は、ディスク上の`Timestamp`（`エンティティ: EntityId /
Timestamp / LvidState`参照）を暦として解釈した後の値であり、両者は別物である。
各値は UTC を基準にした時点であり、ディスクに記録された UTC からの差は変換時に反映済みである。
変換規則は [functional-design-udf-tree.md](functional-design-udf-tree.md)「icb_reader」節が定める。
`FileTime` をマイクロ秒単位にするのは、UDF の日時の精度がマイクロ秒までであり、マイクロ秒単位の 64 ビット整数
（約 ±29 万年）なら UDF の年の欄（Int16）のどの値でも溢れないためである。ナノ秒単位（`system_clock` の既定）では
約 1677〜2262 年しか表せない。無効の印が付いた日時も値は持つ（`stat(2)` はその値を返し、`rurifs-dump` は
`null` / `-` を出す）。

```cpp
struct InodeAttr {
    Ino           ino = 0;
    FileKind      kind = FileKind::kUnsupported;
    // 隠しか (F-16)。ツリーを組み立てるときに最初に見つけた名前の、File Characteristics の Existence ビット。
    // ルートと、マウントの後に作ったものは偽
    bool          is_hidden = false;
    // Information Length。リンク先を復元できたシンボリックリンクでは、FileSystem::getattr() が
    // リンク先の文字列のバイト数に置き換える。
    std::uint64_t size = 0;
    std::uint32_t link_count = 1;    // File Link Count (F-02)
    // 種別ビットを含む st_mode。`inode_mode_of(kind, permissions)` (common レイヤーの
    // file_mode) が、File Entry の Permissions 欄と File Type
    // から組み立てる。Alternate Permissionsを使わない理由は
    // `functional-design-udf-tree.md`「XattrMapper」を参照。
    std::uint32_t mode = 0;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    // デバイス番号 (F-02)。Device Specification Extended Attributeの
    // Major/Minor Device Identificationを`makedev()`と同じ規則で1語に詰めた値。
    // ブロック/キャラクタデバイス以外では0。取り出し方は`functional-design-udf-tree.md`
    // 「ExtendedAttributeParser」を参照。
    std::uint64_t rdev = 0;
    // st_blocks (512 バイト単位)。**Allocation Descriptor の種別 0 と種別 1 の長さの和**から
    // 算出する。種別 2 (未割当) は媒体を消費しないため含めない。embedded data のファイルは中身の長さから
    // 算出する。ノードの値は dirty のデータを含まず、FileSystem::getattr() が足す。
    // File Entry の LogicalBlocksRecorded (種別 0 のみ) とは**別の値**であり、
    // 計算を共有しない (F-02 / F-31)。
    std::uint64_t blocks = 0;
    Timestamps    times;
};

// readdir(2) の応答 (F-02)。cookie 以降の残りを指すだけで、複製しない。
// FileSystem::readdir() が返す span は Snapshot が生きているあいだ有効である。
// FsStat と併せて include/rurifs/fs/file_system.hpp が持つ (FileSystem の応答型
// であり、UDF レイヤーから参照されないため common/types.hpp には置かない)。
struct DirSpan {
    std::span<const DirEntry> entries;   // cookie 以降の残り全部
    std::uint64_t first_cookie = 0;      // entries[0] に対応する cookie
};

// statfs(2) の応答 (F-01)。
struct FsStat {
    std::uint32_t block_size = kLogicalBlockSize;  // f_bsize / f_frsize = 2048 (F-31)
    std::uint64_t total_blocks = 0;                // f_blocks (論理ブロック単位)
    std::uint64_t free_blocks = 0;                 // f_bfree / f_bavail
    std::uint64_t total_files = 0;                 // f_files。構築済みノード数
    std::uint64_t free_files = 0;                  // f_ffree。読み取り専用では 0
    std::uint32_t name_max = 255;                  // f_namemax (UDF の File Identifier 上限)
};

// 所有者とアクセス権のマッピングポリシー (F-21)。fsレイヤー固有のクラスであり、
// 完全な定義・メソッド一覧は functional-design-fs.md「AttrPolicy」が持つ
// (ここへは値の意味づけのため言及するだけである)。

struct DirEntry {
    std::string name;                // UTF-8 へ変換済み (OSTA Compressed Unicode)
    Ino         ino = 0;
    FileKind    kind = FileKind::kUnsupported;
    bool        hidden = false;      // File Characteristics の Existence ビット (F-02 / F-16)
    std::uint32_t unique_id = 0;     // FID の ICB の long_ad にある UDF Unique ID。ディレクトリを書き直すときに同じ値を書く
};

// ディレクトリの中の名前 1 つを指す
struct DirectoryName {
    Ino         directory = 0;
    std::string name;

    [[nodiscard]] bool operator==(const DirectoryName&) const = default;
};

// File Entry が持つ 2 つの Extended Attributes Space。**ディスク上のバイト列のまま**保持する
// (F-15 / F-28)。マウント時に読み終え、要求時にディスクリードを起こさない。
// 解析結果ではなく生バイト列を持つのは、F-28 で書き戻すときに他 OS 由来の EA を
// 識別子・Subtype・ヘッダチェックサムまでバイト単位で保存するためである。
struct ExtendedAttributeSpaces {
    std::vector<std::byte> embedded;  // File Entry 内の Extended Attributes 欄
    std::vector<std::byte> icb;       // Extended Attribute ICB が指す領域
};

// Extended Attribute 1 件 (F-15 / F-28)。`XattrMapper` が `ExtendedAttributeSpaces` を
// 解析して組み立てる。解析は CPU だけで完結し、ディスクリードを伴わない。
struct XattrEntry {
    std::string  name;               // "user.foo" 等、名前空間を含む完全名
    std::vector<std::byte> value;    // 中身は解釈しない不透明なバイト列
    bool         read_only = false;  // user.udf.* は書き込み不可 (F-15 / F-28)
};

// Extended Attribute が置かれていた領域。
enum class ExtendedAttributeSpace : std::uint8_t {
    kEmbedded,  // File Entry に embedded された Extended Attributes Space
    kIcb,       // Extended Attribute ICB が指す Extended Attributes Space
};

// 解析した Extended Attribute 1 件を、マッピングする前の形のまま保持する。
// rurifs-dump --section=xattr はマッピング後の XattrEntry と併せてこれを出力する。
// マッピング規則で公開されない Extended Attribute が媒体上に存在することを確認できるようにするため。
struct RawExtendedAttribute {
    std::uint32_t type = 0;    // Attribute Type
    std::uint8_t subtype = 0;  // Attribute Subtype
    std::uint32_t length = 0;  // Attribute Length (A_L)。4 の倍数でなければならない
    ExtendedAttributeSpace space = ExtendedAttributeSpace::kEmbedded;
    std::optional<std::string> identifier;  // Implementation/Application Use の識別子。他の種別では値を持たない
    std::vector<std::byte> payload;         // 種別ごとの可変部（先頭の共通12バイトを除いた残り）
};

// 1 ファイルが保持する Extended Attributes Space の合計の上限 (バイト)。F-28 の
// 1 ファイルあたりの合計は、この大きさで数える。壊れた媒体が巨大な
// エクステントを宣言してもメモリが際限なく増えないようにする。
inline constexpr std::size_t kMaxExtendedAttributeBytes = std::size_t{256} * 1024;

using EmbeddedData = std::vector<std::byte>;   // embedded data (F-02)
using SymlinkTarget = std::string;             // 復元済みの POSIX パス文字列 (F-02)

// embedded data (immediate allocation) と外部エクステントを統一して扱う
using FileContent = std::variant<
    EmbeddedData,               // embedded data (F-02)
    std::vector<FileExtent>,    // 外部エクステント列
    SymlinkTarget>;             // 復元済みの POSIX パス文字列 (F-02)
```

**制約**:
- `children_`（`Node`の保持する子の一覧）は名前の**バイト列昇順**で整列する。UTF-8 の
  バイト列比較で決定的に整列させ、ロケールに依存させない
- Deleted ビットが立つ File Identifier Descriptor は `Node::children_` に含めない (F-02)

### Node

**説明**: メタデータツリーのノード。**バージョン単位で不変** (F-20)。構築完了後、
いかなるフィールドも変更されない。`include/rurifs/fs/metadata_tree.hpp`に実体を
持つが、`rurifs-dump`の表示用ツリーからも同じ値が参照される横断的な型のため、
本書（横断的なデータモデル定義）で扱う。

**責務**: 1つのinodeが持つ属性・子・内容・Extended Attributes Space を、不変の形でまとめて保持する (F-20)。

```cpp
class Node {
public:
    Node(InodeAttr attr, std::vector<DirEntry> children, FileContent content,
        std::uint64_t covered_length, bool has_named_streams,
        std::shared_ptr<const ExtendedAttributeSpaces> xattr_spaces,
        const LogicalBlockAddress& icb = {}) noexcept;

    const InodeAttr&               attr() const noexcept;
    // ディレクトリのみ。名前昇順に整列済み (lookup の二分探索のため)
    std::span<const DirEntry>      children() const noexcept;
    // 通常ファイル / シンボリックリンクの内容の所在
    const FileContent&             content() const noexcept;
    // Allocation Descriptor を解決できた範囲 (F-02)。
    // attr_.size より小さい場合、これ以降への read(2) は EIO となる。
    // AED 連鎖の破損・循環・上限超過が起きたファイルでのみ size より小さくなる
    std::uint64_t                  covered_length() const noexcept;
    // Extended Attributes Space (F-15)。Extended Attribute を持たないノードでは nullptr になる。
    const ExtendedAttributeSpaces* xattr_spaces() const noexcept;
    bool                           has_named_streams() const noexcept;
    // File Entry / Extended File Entry の位置
    const LogicalBlockAddress&     icb() const noexcept;

private:
    InodeAttr                attr_;
    std::vector<DirEntry>    children_;
    FileContent              content_;
    // 大多数のノードは Extended Attribute を持たない。空の場合はベクタ 2 本を置かず
    // ポインタ 1 本で済ませる (F-08 のメタデータ常駐メモリ)
    std::shared_ptr<const ExtendedAttributeSpaces> xattr_spaces_;
    std::uint64_t            covered_length_ = 0;
    bool                     has_named_streams_ = false;
    LogicalBlockAddress      icb_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `Node()`（コンストラクタ） | `public` | `attr`/`children`/`content`/`covered_length`/`has_named_streams`/`xattr_spaces`/`icb`: 各フィールドの初期値。`DirectoryTreeBuilder`が組み立てる | - | - |
| `attr` | `public` | なし | ディスク上の生の属性（`InodeAttr`） | 失敗しない |
| `children` | `public` | なし | 子の一覧。ディレクトリのみ非空、名前昇順に整列済み（lookupの二分探索のため） | 失敗しない |
| `content` | `public` | なし | 通常ファイル/シンボリックリンクの内容の所在（`FileContent`） | 失敗しない |
| `covered_length` | `public` | なし | Allocation Descriptor を解決できた範囲 (F-02)。`attr_.size`より小さい場合、これ以降への`read(2)`は`EIO`となる | 失敗しない |
| `xattr_spaces` | `public` | なし | Extended Attributes Space。Extended Attribute を持たないノードでは`nullptr` | 失敗しない |
| `has_named_streams` | `public` | なし | Stream Directory ICBを持つか (F-02)。解釈しないため、「表示していない情報がある」ことを`rurifs-dump`へ伝えるためと、記録できるかの判定のために保持する | 失敗しない |
| `icb` | `public` | なし | File Entry / Extended File Entry の位置 | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `attr_` | `private` | ディスク上の生の属性 |
| `children_` | `private` | 子の一覧。名前のバイト列昇順で整列する |
| `content_` | `private` | 通常ファイル/シンボリックリンクの内容の所在 |
| `xattr_spaces_` | `private` | Extended Attributes Space。大多数のノードは Extended Attribute を持たないため、空の場合はベクタ2本を置かずポインタ1本で済ませる (F-08) |
| `covered_length_` | `private` | Allocation Descriptor を解決できた範囲 |
| `has_named_streams_` | `private` | Stream Directory ICBを持つか |
| `icb_` | `private` | File Entry / Extended File Entry の位置 |

**依存関係**: `InodeAttr` / `DirEntry` / `FileContent` / `ExtendedAttributeSpaces`

**設計上の要点**:
- `Node` は共有ポインタで保持し、バージョン間で共有される。**単一アリーナへの一括確保を行わない**
  (F-20 の構造的制約: ノード単位の生存期間管理が必要)
- **`covered_length_ < attr_.size` のノードを木から除外しない**。
  `readdir` / `getattr` は従来通り成功し、`attr_.size` を切り詰めない。
  `covered_length_` 以降への `read(2)` だけが `EIO` となる (F-02)

### 非メンバ関数: inode_mode_of (`common/file_mode.hpp`)

**説明**: UDF の許可ビットとファイル種別から`st_mode`を組み立てる (F-02 / F-16)。逆に、`st_mode`から Permissions 欄を組み立てる (F-31)。
許可ビットは File Entry の Permissions 欄、ファイル種別は ICB Tag の File Type から得る。udf レイヤー（ツリー構築）と fs レイヤー
（属性の組み立て）の双方が使うため common に置く。

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `inode_mode_of` | `kind`: ファイル種別（`kUnsupported`と列挙外の値では種別ビットを立てない）。`permissions`: File Entry の Permissions 欄（BP44）の値 | 種別ビットと許可9ビットだけを持つ`st_mode` | 全域関数であり失敗しない |
| `udf_permissions_of` | `mode`: `st_mode` | Permissions 欄の値（F-31・F-33）。rwx 9 ビットは`mode`のとおり、Delete は所有者・グループ・その他のそれぞれの Write と同じ、ChAttr は所有者だけ立てる | 全域関数であり失敗しない |
| `type_bits_of`（匿名名前空間） | `kind`: ファイル種別 | 対応する種別ビット（`S_IFDIR`等）。`kUnsupported`と列挙外の値は 0 | 失敗しない |
| `mapped_bit`（匿名名前空間） | `permissions`: 見る値。`udf_bit`: 見るビット。`posix_bit`: 立てるビット（2 つ以上でもよい） | `udf_bit`が立っていれば`posix_bit`、立っていなければ 0。`udf_permissions_of`は向きを逆にして使う | 失敗しない |

**設計上の要点**:
- **Delete と ChAttr は、対応する POSIX の許可が無いが記録する**。UDF は、Delete を Write に合わせて立てることを推奨し、
  Windows はこの 2 つのビットに従うと定めている。どちらも 0 で記録したファイルとディレクトリを Windows の標準の UDF で見ると、
  すべて読み取り専用の属性になった。ChAttr を所有者だけにするのは、UNIX では所有者だけが属性を変えられるためである
- **`udf_permissions_of`は今の Permissions 欄を受け取らない**。新しく作るときと File Entry を書き直すときで、同じ`mode`なら同じ値にするためである
- Alternate Permissionsをマッピングの対象にしない理由は`functional-design-udf-tree.md`
  「XattrMapper」を参照

### エンティティ: VolumeLayout(マウント時に確定するディスクの静的情報)

```cpp
enum class MediaType : std::uint8_t { kBdRom, kBdR, kBdRe, kCd, kDvd, kHdDvd, kRemovableDisk, kUnknown };
enum class DiscStatus : std::uint8_t { kEmpty, kIncomplete, kFinalized, kOther };

struct MediaInfo {
    MediaType     type = MediaType::kUnknown;   // GET CONFIGURATION (F-05)
    DiscStatus    status = DiscStatus::kOther;  // READ DISC INFORMATION (F-19)
    std::uint64_t total_blocks = 0;             // READ CAPACITY (F-05)
    bool          sequential_without_pow = false;  // BD-R SRM で POW 機能が current でない (F-19)
    bool          has_pseudo_overwrite = false;    // BD-R SRM で POW 機能が current（SRM+POW）(F-22)
};

// ドライブが今のディスクへ書けるかと、Streaming または VNR (Verify Not Required) を指定した WRITE(12) を受け付けるか。
// -o ro でないマウントで MountLifecycle が identify_write_features() で得て、classify_write_support() と
// MetadataCommitter の書き方（DataWriteMode）を決めるのに使う
struct WriteFeatures {
    bool can_write = false;   // BD Write Feature が Current
    bool can_stream = false;  // Real Time Streaming Feature が Current で、SW（Stream Writing）が 1 (F-36)
    bool can_vnr = false;     // BD Write Feature が Current で、SVNR（Supports Verify Not Required）が 1 (F-36)
};

// VRS で記録したセクタ 1 件
struct VolumeRecognitionEntry {
    Lba         lba = 0;
    std::string identifier;      // 5 バイトの識別子 (BEA01 / NSR03 など)。表示できないバイトは \xNN
};

// 発見した AVDP 1 件
struct AnchorRecord {
    Lba      lba = 0;
    ExtentAd main_vds;
    ExtentAd reserve_vds;
};

// VolumeLayout のどの段階を読み終えたか。VolumeProbe が段階を読み終えるたびに立てる。
// 読めていない段階の欄は既定値のまま残る
struct VolumeStages {
    bool recognition = false;      // VRS (読み出しエラー以外で走査が止まった)
    bool anchors = false;          // AVDP
    bool descriptors = false;      // VDS の PVD と LVD
    bool partition_maps = false;   // Partition Map
};

struct VolumeLayout {
    VolumeStages                        stages;               // 読めた段階 (LVID は integrity の有無)
    std::vector<VolumeRecognitionEntry> volume_recognition;   // 走査した順 (F-11 の vrs 節)
    std::vector<AnchorRecord>           anchors;              // 探索順。先頭が主 (F-02)
    std::string                         volume_identifier;    // ラベル (同定には使わない: F-30)
    std::vector<std::byte>              volume_set_identifier;// 生 128 バイト
    EntityId                            implementation_id;    // F-24 / F-30 の判定に用いる
    EntityId                            domain_id;            // LVD の Domain Identifier。classify_format() と書き込み禁止の判定に使う
    std::string                         logical_volume_identifier;  // LVD 由来
    std::vector<PartitionEntry>         partitions;
    LogicalBlockAddress                 file_set_location;
    std::optional<LvidState>            integrity;            // 整合性計数・記録日時 (F-30)
    std::optional<SessionExtent>        session;              // 読んだセッション。セッションの一覧を持たない媒体では nullopt (F-02)
};

// Metadata Partition Map の中身
struct MetadataPartitionMapPayload {
    LogicalBlockAddress                metadata_file_icb;
    LogicalBlockAddress                metadata_mirror_file_icb;
    std::optional<LogicalBlockAddress> metadata_bitmap_file_icb;       // 無ければ nullopt
    std::uint32_t                      allocation_unit_size = 0;       // 論理ブロック数
    std::uint16_t                      alignment_unit_size = 0;        // 論理ブロック数
    bool                               duplicate_metadata_flag = false;
    std::optional<PartitionRef>        read_only_partition;            // Metadata Partition の中のファイルが中身を置いてよい read-only の partition
};

struct PartitionEntry {
    PartitionRef        reference_number = 0;
    PartitionMapKind    kind = PartitionMapKind::kPhysical;
    Lba                 starting_location = 0;   // Physical Partition の開始 LBA
    std::uint64_t       length_blocks = 0;
    std::uint64_t       free_blocks = 0;         // LVID の Free Space Table の値。rurifs-dump もこの値を出す
    std::optional<MetadataPartitionMapPayload> metadata_payload;  // kind が kMetadata のときだけ値を持つ
    std::uint32_t       access_type = 0;         // Partition Map が指す Partition Descriptor の Access Type
    bool                has_unallocated_space_table = false;   // Partition Header の Unallocated Space Table の長さが 0 でない
    bool                has_unallocated_space_bitmap = false;  // Partition Header の Unallocated Space Bitmap の長さが 0 でない
    std::uint32_t       unallocated_space_bitmap_block = 0;     // Unallocated Space Bitmap の partition の中の位置
};

// Free Space Table の値が「空きが不明」を表す値
inline constexpr std::uint64_t kUnknownFreeSpace = 0xFFFFFFFF;

// File Set Descriptor の要点。
// DirectoryTreeBuilder::read_file_set() が VolumeLayout::file_set_location から読む。
// ツリーを組み立てずに File Set の情報だけを表示する経路があるため、
// VolumeLayout とは別の型にしてある (F-11 の fileset 節)。
struct FileSetInfo {
    LogicalBlockAddress location;              // FSD 自身の論理位置
    LogicalBlockAddress root_directory_icb;    // ルートディレクトリの ICB
    std::string         logical_volume_identifier;  // FSD 側の値 (LVD 側とは別に持つ)
    std::string         file_set_identifier;
    std::uint32_t       file_set_number = 0;
    EntityId            domain_id;             // FSD 側の Domain Identifier。Write-Protect の判定に使う
    LogicalBlockAddress system_stream_directory_icb;  // (0, 0) なら System Stream Directory が無い
};

enum class PartitionMapKind : std::uint8_t {
    kPhysical,    // Type 1
    kSparable,    // Type 2 *UDF Sparable Partition (非サポート。検出のみ行う。A-24)
    kMetadata,    // Type 2 *UDF Metadata Partition (F-02)
    kVirtual,     // Type 2 *UDF Virtual Partition (非サポート。検出のみ行う)
    kUnsupported, // 未知の Partition Map
};
```

### エンティティ: FileSystemHandle / RequestContext

```cpp
// MountLifecycle::startup() が返す、マウント 1 回分の生存を束ねるハンドル。
// FUSE レイヤー（main.cpp）はこれを保持し、FileSystem の構築に必要な部品を
// 直接取り出す。
struct FileSystemHandle {
    std::unique_ptr<OpticalDevice> device;
    std::unique_ptr<DeviceIoLock>  lock;
    std::unique_ptr<SnapshotSource> tree_source;
    PartitionMapper                partitions;
    std::uint64_t                  medium_blocks;  // BlockCache::Config::medium_blocks の出どころ（既定値を置かない）
    std::uint64_t                  drive_free_blocks;  // ドライブから得た空き。Free Space Table の値が不明な partition の空き。読み書きできる BD-R は TrackSpace の値
    bool                           is_writable;    // 読み書きできるマウントにするか
    // 読み書きできるマウントのときだけ持つ。空き領域（FreeSpace）は metadata_committer が持つ
    std::unique_ptr<MetadataCommitter> metadata_committer;
    std::unique_ptr<TreeWriter>        tree_writer;
    // F-30。読み書きできるマウントでジャーナルを使えるときだけ journal を持つ
    std::unique_ptr<FileCalls>         file_calls;     // journal_store と journal が使う
    std::unique_ptr<JournalStore>      journal_store;
    std::unique_ptr<Journal>           journal;
    std::vector<Sequenced<ChangeRecord>> replay;      // 当てる変更のログのレコード（main が戻した後に空にする）
    std::optional<JournalKey>          journal_key;   // main が始めるジャーナルの識別鍵
    bool                               continues_journal;  // 当てたジャーナルに続けて書くか
    std::uint64_t                      next_sequence; // 変更のログの次の通し番号
    std::vector<DirectoryName>         second_names;  // 変更を当てた後に、解消したかを調べる名前（DirectoryTreeBuilder::second_names()）
};

// 要求 1 件の処理文脈。FUSE レイヤーが fuse_req_t から組み立て、
// ファイルシステムレイヤーへ渡す。定義は include/rurifs/fs/request_context.hpp
// に置く (この型を読むのは AttrPolicy と XattrView であり、FUSE レイヤーではない)。
struct RequestContext {
    // fuse_req_ctx 由来 (リクエストごとに変わる)
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    bool          has_cap_sys_admin = false;   // trusted.* の可否 (F-15)

    // マウント全体で不変
    const AttrPolicy& attr_policy;             // F-21
    Statistics&       stats;
    Logger&           log;
};
```

**制約**:
- **M3-b の実装では Pimpl 化を見送った**。当初はここに書いた通り、FUSE レイヤーが
  `BlockCache` / `PartitionMapper` などのヘッダを include しないよう `FileSystemHandle`
  を Pimpl にする想定だったが、`src/fuse/main.cpp` は `FileSystem` を組み立てる際に
  いずれにせよ `BlockCache`/`RetryingBlockReader`/`PartitionMapper` を直接構築する必要が
  あり、Pimpl で隠しても `main.cpp` 側の include は減らない。そのため
  単純な集約体（`struct`）にとどめた。**この include 隠蔽は architecture.md が
  定める規則ではなく、本書が独自に置いていた設計目標**であり、`FuseAdapter`
  自体は依然として `FileSystem`/`XattrView` を介して下位レイヤーへアクセスするだけで、
  レイヤー間の依存方向（上位 → 下位）そのものは崩れていない
- 所有権を持つメンバは宣言の逆順で解体される。デストラクタの明示定義は無い
  （イジェクト抑止の解除と、`-o eject_on_unmount` のときの排出は `MountLifecycle::shutdown()` が行う）
- `medium_blocks` は `MountLifecycle::startup()` が確定させた媒体のブロック数である
  （求め方は `functional-design-fuse.md`「`startup()` の流れ」3）。`main.cpp` は `BlockCache::Config` を
  組み立てる際にこの値を使う。`MediaInfo` 全体ではなくこの値だけを
  持たせるのは、`main.cpp` が必要とする値がこれ 1 つだけであるため
- `medium_blocks` は既定値を置かない。値の行き先である
  `BlockCache::Config::medium_blocks` が既定値を置かない設計であるのと同じ理由
  （`functional-design-block.md`「BlockCache」参照）。既定値を持たせると、
  `startup()` に成功経路が増えたときにこの欄を書き忘れてもコンパイルが通り、
  値が意図しない既定のまま残る
- `RequestContext` が存在するのは、**`fuse_req_t` をファイルシステムレイヤーへ
  漏らさない**ためである。下位レイヤーは libfuse の型を知らない
- **置き場所はファイルシステムレイヤー** (`include/rurifs/fs/request_context.hpp`)
  とする。この型を読むのは `AttrPolicy` と `XattrView` であり、FUSE レイヤーの
  ディレクトリへ置くと、ファイルシステムレイヤーが上位のヘッダを include することになる
- リクエストごとに値として組み立てる。マウント全体で不変の部分は参照で持つ
- **`RequestContext`は`const AttrPolicy&`/`Statistics&`/`Logger&`の参照を保持するため、
  指す先より長く生かしてはならない**。要求ごとにスタック上へ組み立てて使う

### Virtual Partition (VAT) と Sparable Partition の非サポート

rurifs は **Virtual Partition Map (Type 2, `*UDF Virtual Partition`) と Virtual Allocation Table、
Sparable Partition Map (Type 2, `*UDF Sparable Partition`) と Sparing Table をサポートしない**
(PRD「スコープ外」、A-7・A-24)。論理ブロックの読み替え機構として実装するのは
**Metadata Partition だけに限定する**。

**設計への反映**（Virtual Partition と Sparable Partition で同じ扱いにする）:

| 箇所 | 扱い |
|------|------|
| `PartitionMapper` | `kVirtual`・`kSparable` に対する `to_physical()` の実装を**持たない**。VAT・Sparing Table を辿るコードパスが存在しない |
| `VolumeProbe` | Partition Map の解析時に `*UDF Virtual Partition` / `*UDF Sparable Partition` を検出したら `kVirtual` / `kSparable` として記録し、走査は続ける（エラーにしない）。非対応の判定は `classify_format()` が `kVirtualPartition` / `kSparablePartition` として行う。Sparing Table は読まない |
| `MountLifecycle` | `classify_format()` が上記を返すため、理由（`to_string(FormatSupport)`）付きの `kUnsupportedFormat` でマウントを失敗させる (F-04) |
| `rurifs-dump` | `--section=partition` で `kind: "virtual"` / `kind: "sparable"` および `"supported": false` を出力する。**解析は継続する**(利用者が非サポートを判別できるようにする) |
| テスト | Virtual Partition Map・Sparable Partition Map を含むディスクイメージを生成し、(a) クラッシュしないこと (b) マウントが理由付きで失敗すること (c) `rurifs-dump` が Partition Map を列挙できることを検証する |

**非サポートとする根拠**: VAT は sequential recording のメディア (CD-R / DVD-R) で追記のたびに変化する
ファイル構造を成立させるための機構である。rurifs が対象とする BD-R では
Pseudo OverWrite (POW) がこの役割を担うため、対象メディアで VAT が必須になる状況がない。
VAT を実装すると、partition mapping に「マウント中に内容が変化しうる間接表」という
第 3 の経路が加わり、F-20 のスナップショット設計と P1 の書き込み経路の双方に
恒常的な複雑さを持ち込むことになる。

Sparable Partition を非サポートとする根拠は A-24 にある。BD は規格上 Sparable Partition Map と Sparing Table を記録せず、
Defect Management はドライブが行う。検出時に表を無視して Physical Partition として読まないのは、表を持つディスクでは
交替済みのブロックを交替前の位置から読み、誤った内容を黙って返すためである。

### ER 図

```mermaid
erDiagram
    VOLUME_LAYOUT {
        string volume_identifier
        bytes volume_set_identifier
    }
    PARTITION_ENTRY {
        uint16 reference_number PK
        string kind
        uint64 starting_location
        uint64 length_blocks
    }
    METADATA_PARTITION {
        uint16 reference_number PK
        uint32 alignment_unit_size
        bool duplicate_flag
    }
    NODE {
        uint64 ino PK
        string kind
        uint64 size
        uint32 link_count
    }
    DIR_ENTRY {
        uint64 parent_ino FK
        string name
        uint64 child_ino FK
        bool hidden
        uint32 unique_id
    }
    FILE_EXTENT {
        uint64 ino FK
        uint64 file_offset
        uint64 length
        uint16 partition_reference FK
    }
    XATTR_ENTRY {
        uint64 ino FK
        string name
        bytes value
    }

    VOLUME_LAYOUT ||--o{ PARTITION_ENTRY : contains
    PARTITION_ENTRY ||--o| METADATA_PARTITION : "kind = kMetadata"
    VOLUME_LAYOUT ||--|| NODE : "root_directory_icb"
    NODE ||--o{ DIR_ENTRY : "children (directory only)"
    DIR_ENTRY }o--|| NODE : "points to (hard link: many-to-one)"
    NODE ||--o{ FILE_EXTENT : "content"
    NODE ||--o{ XATTR_ENTRY : has
    FILE_EXTENT }o--|| PARTITION_ENTRY : "resolved via"
```

> `DIR_ENTRY` から `NODE` への多対一が、F-02 のハードリンク要件(複数の FID が同一 ICB を指す)を表す。多対一になるのはファイルだけで、ディレクトリを指す 2 つ目以降の FID はツリー構築が除く。

---

