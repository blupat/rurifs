# 機能設計書: UDF レイヤー（descriptor と文字列の解析）

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
UDF レイヤーのうち、descriptor・文字列のバイト列を値へ解釈する部品（I/O を行わない）の
クラス詳細を定める。UDF レイヤーのクラス図は [functional-design-udf.md](functional-design-udf.md) にある。

---

## Descriptor

**説明**: Tag Identifierごとの具象 descriptor(`PrimaryVolumeDescriptor`等20種類)が
実装する共通インターフェース。全ての具象 descriptor はこれを継承し、`accept()`で
Visitorパターンにより種別ごとの処理を可能にする。

**責務**: 全 descriptor に共通するTag(`DescriptorTag`)の保持と、種別を問わない扱い
(Tag Identifierの取得、Visitor受け入れ)を提供する。

**インターフェース**:
```cpp
class Descriptor {
 public:
  Descriptor() = delete;
  virtual ~Descriptor() = default;

  [[nodiscard]] virtual TagId tag_identifier() const noexcept = 0;

  virtual void accept(DescriptorVisitor& visitor) const = 0;

  [[nodiscard]] const DescriptorTag& tag() const noexcept { return tag_; }

 protected:
  explicit Descriptor(const DescriptorTag& tag) noexcept : tag_(tag) {}

 private:
  DescriptorTag tag_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `tag_identifier` | `public`(純粋仮想) | なし | この descriptor のTag Identifier(具象クラスごとの固定値。`UnknownDescriptor`だけはタグの実値をそのまま返す) | 失敗しない |
| `accept` | `public`(純粋仮想) | `visitor`: 種別ごとの処理を実装したVisitor | なし（`void`） | 失敗しない |
| `tag` | `public` | なし | 構築時に検証済みの`DescriptorTag`への参照 | 失敗しない |
| `Descriptor`(コンストラクタ) | `protected` | `tag`: 検証済みのタグ | - | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `tag_` | `private` | 構築時に検証済みの`DescriptorTag`。`tag()`で公開する |

**依存関係**: なし

**設計上の要点**:
- 既定コンストラクタを`= delete`し、`protected`のタグ受け取りコンストラクタだけを
  提供する。タグを検証せずに構築できる経路を作らない
- `DescriptorVisitor::visit()`は全て純粋仮想にしてある。既定の空実装を置くと、
  対応を書き忘れても気づけないうえ、呼ばれない関数本体が構造カバレッジの穴になる
- 20個の具象クラス(`PrimaryVolumeDescriptor`等、下記「Descriptor 具象クラス」の
  一覧を参照)は、`FileIdentifierDescriptor`を除き、Tag Identifierごとの固定フィールドを持つだけの値型であり、
  メソッドは`tag_identifier()`/`accept()`の機械的なオーバーライドのみである。
  値型のため個別のクラス詳細は設けない

## DescriptorVisitor

**説明**: `Descriptor::accept()`が呼ぶ、種別ごとの処理のインターフェース。

**責務**: 具象 descriptor の種別ごとに`visit()`の多重定義を 1 つずつ持ち、種別ごとの処理を
`dynamic_cast`無しに書けるようにする。

**インターフェース**:
```cpp
class DescriptorVisitor {
 public:
  DescriptorVisitor() = default;
  virtual ~DescriptorVisitor() = default;

  virtual void visit(const PrimaryVolumeDescriptor& descriptor) = 0;
  virtual void visit(const AnchorVolumeDescriptorPointer& descriptor) = 0;
  virtual void visit(const VolumeDescriptorPointer& descriptor) = 0;
  virtual void visit(const ImplementationUseVolumeDescriptor& descriptor) = 0;
  virtual void visit(const PartitionDescriptor& descriptor) = 0;
  virtual void visit(const LogicalVolumeDescriptor& descriptor) = 0;
  virtual void visit(const UnallocatedSpaceDescriptor& descriptor) = 0;
  virtual void visit(const TerminatingDescriptor& descriptor) = 0;
  virtual void visit(const LogicalVolumeIntegrityDescriptor& descriptor) = 0;
  virtual void visit(const UnknownDescriptor& descriptor) = 0;
  virtual void visit(const FileSetDescriptor& descriptor) = 0;
  virtual void visit(const FileIdentifierDescriptor& descriptor) = 0;
  virtual void visit(const AllocationExtentDescriptor& descriptor) = 0;
  virtual void visit(const IndirectEntry& descriptor) = 0;
  virtual void visit(const TerminalEntry& descriptor) = 0;
  virtual void visit(const FileEntry& descriptor) = 0;
  virtual void visit(const ExtendedAttributeHeaderDescriptor& descriptor) = 0;
  virtual void visit(const UnallocatedSpaceEntry& descriptor) = 0;
  virtual void visit(const SpaceBitmapDescriptor& descriptor) = 0;
  virtual void visit(const PartitionIntegrityEntry& descriptor) = 0;
  virtual void visit(const ExtendedFileEntry& descriptor) = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `DescriptorVisitor()`（コンストラクタ） | `public` | なし | - | - |
| `~DescriptorVisitor()`（デストラクタ） | `public virtual` | なし | - | - |
| `visit`（21 の多重定義） | `public`(純粋仮想) | `descriptor`: 訪問した具象 descriptor | なし（`void`） | 実装依存 |

**フィールド一覧**: なし（データメンバを持たない）

**依存関係**: 具象 descriptor の各クラス（前方宣言のみ）

## DescriptorFactory

**説明**: `DescriptorFactory`はDescriptor Tagを検証し、Tag Identifierごとの
具象 descriptor を生成する。未知のTag Identifierはエラーにせず`UnknownDescriptor`
として返す。

**責務**: Tag Identifier から具体型を生成し、Tag Checksum と CRC を検証する (F-07)。

**インターフェース**:
```cpp
class DescriptorFactory {
 public:
  [[nodiscard]] static Result<std::unique_ptr<Descriptor>> parse(std::span<const std::byte> raw,
                                                                  Lba expected_lba);

  [[nodiscard]] static std::optional<std::uint64_t> recover_record_length(
      std::span<const std::byte> raw, Lba expected_lba);

 private:
  [[nodiscard]] static Result<DescriptorTag> verify_tag(std::span<const std::byte> raw,
                                                         Lba expected_lba);
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `parse` | `public static` | `raw`: descriptor の先頭から始まるバイト列（長さは descriptor 以上であればよい）。`expected_lba`: この descriptor を読んだ Logical Block Number（Tag Locationと照合する）。第3部(ボリューム構造)の descriptor ではボリューム基準の絶対な論理セクタ番号、第4部(ファイル構造)の descriptor では partition 相対の Logical Block Number を渡す(`functional-design-data-model.md`「制約」) | 生成した`Descriptor`。未知のTag Identifierでは`UnknownDescriptor`（エラーにしない） | Tagが壊れている場合は`kBadTagChecksum`/`kBadTagCrc`/`kTagLocationMismatch`/`kTruncatedDescriptor`/`kUnsupportedFormat` |
| `recover_record_length` | `public static` | `raw`/`expected_lba`: `parse`と同じ | タグを検証できれば、その descriptor の記録長(4バイト境界へ切り上げ後)。Tag Identifierによらず、タグの検証結果だけで決まる | タグ自体が検証できなければ`std::nullopt` |
| `verify_tag` | `private static` | `raw`/`expected_lba`: `parse`と同じ | 検証済みの`DescriptorTag`(Tag Checksum・Descriptor CRC・Tag Locationがいずれも一致) | チェックサム不一致・CRC不一致・位置不一致・切り詰めのいずれかで`Error` |
| `unsupported` | `-`（匿名名前空間） | `detail`: 説明 | `kUnsupportedFormat`の`Error` | 失敗しない |
| `parse_primary_volume` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `PrimaryVolumeDescriptor`。Volume Descriptor Sequence Number・Primary Volume Descriptor Number・Volume Identifier（dstring）・Volume Sequence Number・Maximum Volume Sequence Number・Volume Set Identifier（128 バイト）・Application Identifier・Recording Date and Time・Implementation Identifier | 範囲を超える読み出しは`kTruncatedDescriptor`。Volume Identifier を復号できなければその`Error` |
| `parse_anchor_volume_pointer` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `AnchorVolumeDescriptorPointer`。Main / Reserve Volume Descriptor Sequence Extent | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_volume_descriptor_pointer` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `VolumeDescriptorPointer`。Volume Descriptor Sequence Number・Next Volume Descriptor Sequence Extent | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_implementation_use_volume` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `ImplementationUseVolumeDescriptor`。Volume Descriptor Sequence Number・Implementation Identifier・Logical Volume Identifier（dstring。LVI Charset は読み飛ばす） | 範囲を超える読み出しは`kTruncatedDescriptor`。Logical Volume Identifier を復号できなければその`Error` |
| `parse_partition` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `PartitionDescriptor`。Volume Descriptor Sequence Number・Partition Flags・Partition Number・Partition Contents・Access Type・Partition Starting Location・Partition Length・Implementation Identifier（Partition Contents Use は読み飛ばす） | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_logical_volume` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `LogicalVolumeDescriptor`。Volume Descriptor Sequence Number・Logical Volume Identifier（dstring）・Logical Block Size・Domain Identifier・File Set の位置・Map Table Length・Number of Partition Maps・Implementation Identifier・Integrity Sequence Extent と、`read_partition_maps`で読んだ Partition Map | 範囲を超える読み出しは`kTruncatedDescriptor`。Logical Volume Identifier を復号できなければその`Error`。`read_partition_maps`の失敗（件数が`kMaxPartitionMaps`を超える、Length が 2 未満で`kUnsupportedFormat`） |
| `parse_unallocated_space` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `UnallocatedSpaceDescriptor`。Volume Descriptor Sequence Number・Number of Allocation Descriptors と、その数の extent_ad | 範囲を超える読み出しは`kTruncatedDescriptor`。件数が`kMaxAllocationDescriptors`を超えれば`kUnsupportedFormat` |
| `parse_terminating` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `TerminatingDescriptor`。本体に値を持たないため何も読まない | 失敗しない |
| `parse_logical_volume_integrity` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `LogicalVolumeIntegrityDescriptor`。Recording Date and Time・Integrity Type・Next Integrity Extent・Next Unique ID・Number of Partitions・Length of Implementation Use と、`read_uint32_table`で読む Free Space Table・Size Table、`read_lvid_implementation_use`で読む Implementation Use | 範囲を超える読み出しは`kTruncatedDescriptor`。Number of Partitions が`kMaxPartitions`を超えれば`kUnsupportedFormat` |
| `parse_file_set` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `FileSetDescriptor`。Recording Date and Time・File Set Number・File Set Descriptor Number・Logical Volume Identifier（dstring）・File Set Identifier（dstring）・Root Directory ICB の位置・Domain Identifier・System Stream Directory ICB の位置（Interchange Level 等と Next Extent は読み飛ばす） | 範囲を超える読み出しは`kTruncatedDescriptor`。2 つの dstring のどちらかを復号できなければその`Error` |
| `parse_file_identifier` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `FileIdentifierDescriptor`。File Version Number・File Characteristics・ICB の位置と、Implementation Use を読み飛ばした後ろの File Identifier（CS0） | 範囲を超える読み出しは`kTruncatedDescriptor`。File Identifier を復号できなければその`Error` |
| `parse_allocation_extent` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `AllocationExtentDescriptor`。Previous Allocation Extent Location・Length of Allocation Descriptors と、その長さの Allocation Descriptor の列 | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_indirect_entry` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `IndirectEntry`。ICB Tag・Indirect ICB の位置 | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_terminal_entry` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `TerminalEntry`。ICB Tag | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_file_entry` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `FileEntry`。ICB Tag から Length of Allocation Descriptors までの固定欄と、それぞれの長さの Extended Attributes・Allocation Descriptors（または埋め込みデータ） | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_extended_attribute_header` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `ExtendedAttributeHeaderDescriptor`。Implementation Attributes Location・Application Attributes Location | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_unallocated_space_entry` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `UnallocatedSpaceEntry`。ICB Tag・Length of Allocation Descriptors と、その長さの Allocation Descriptor の列 | 範囲を超える読み出しは`kTruncatedDescriptor`。長さが`kMaxAllocationDescriptorsBytes`を超えれば`kUnsupportedFormat` |
| `parse_space_bitmap` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `SpaceBitmapDescriptor`。Number of Bits・Number of Bytes と、その長さのビットマップ | 範囲を超える読み出しは`kTruncatedDescriptor`。Number of Bytes が`kMaxBitmapBytes`を超えれば`kUnsupportedFormat` |
| `parse_partition_integrity_entry` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `PartitionIntegrityEntry`。ICB Tag・Recording Date and Time・Integrity Type・Implementation Identifier（Implementation Use は読まない） | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_extended_file_entry` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `ExtendedFileEntry`。ICB Tag から Length of Allocation Descriptors までの固定欄（Object Size・Creation Time・Stream Directory ICB を含む）と、それぞれの長さの Extended Attributes・Allocation Descriptors（または埋め込みデータ） | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `read_partition_maps` | `-`（匿名名前空間） | `fields`: 読み出し位置。`descriptor`: Number of Partition Maps を読み終えた Logical Volume Descriptor | なし（`Result<void>`）。マップを`read_partition_map`で 1 つずつ読み、記録された長さだけ進めて`partition_maps`へ積む | 件数が`kMaxPartitionMaps`を超えれば`kUnsupportedFormat`、各マップの失敗はその`Error` |
| `read_partition_map` | `-`（匿名名前空間） | `fields`: 読み出し位置。`start`: マップの先頭位置 | Type・Length と、Type 1 ならボリューム順序番号と partition 番号、Type 2 ならさらに Partition Type Identifier。識別子が Metadata Partition なら`read_metadata_fields`の結果。未知の Type は Type と Length だけを持つ（判定は`VolumeProbe`が行う） | Length が 2 未満なら`kUnsupportedFormat`（長さ 0 を認めると次のマップへ進めない）、読み出しの失敗はその`Error` |
| `read_metadata_fields` | `-`（匿名名前空間） | `fields`: 読み出し位置。`start`: マップの先頭位置。`record`: Type 2 の共通部分を読んだ記録 | Metadata File・Mirror File・Bitmap File の位置、Allocation Unit Size、Alignment Unit Size、Duplicate Flag を足した記録。マップの長さが Flags 欄に届かなければ足さずに返す | 読み出しの失敗はその`Error` |
| `read_lvid_implementation_use` | `-`（匿名名前空間） | `fields`: 表の直後を指す読み出し位置。`descriptor`: 読み込み先 | なし（`void`）。Implementation Use が 46 バイト以上なら、Implementation Identifier・ファイル数・ディレクトリ数・リビジョン 3 つを読み、`has_implementation_use`を`true`にする | 失敗しない（読み出しの失敗は`fields`が覚える） |
| `read_uint32_table` | `-`（匿名名前空間） | `fields`: 読み出し位置。`table`: 積み先。`count`: 個数 | なし（`void`）。32 ビット値を`count`個積む（Free Space Table と Size Table に使う） | 失敗しない（同上） |
| `compute_tag_checksum` | `-`（匿名名前空間） | `raw`: タグを含むバイト列 | タグ 16 バイトのうち 5 バイト目（Tag Checksum 自身）を除く 15 バイトの和の下位 8 ビット | 失敗しない |
| `verify_descriptor_crc` | `-`（匿名名前空間） | `raw`: descriptor のバイト列。`tag`: 読んだタグ | なし（`Result<void>`）。Descriptor CRC Length が 0 なら検証しない（CRC が記録されていない） | CRC の対象がバイト列に収まらなければ`kTruncatedDescriptor`、CRC が一致しなければ`kBadTagCrc` |

**フィールド一覧**: なし(データメンバを持たない。全メソッドが`static`)

**依存関係**: `ByteReader`(本体の読み出し)、`FieldReader`(各欄の読み出し)、`crc_ccitt`(Descriptor CRC の検証)

**設計上の要点**:
- 未知の Tag Identifier は `UnknownDescriptor` として生成し、エラーにしない (F-07)
- Partition Integrity Entry の Implementation Use は解釈しない。`DirectoryTreeBuilder`
  はこの descriptor を辿らないため、読んでも使う箇所が無い
- `parse` は `raw.size()` を超える読み出しを構造的に起こさない。
  各 descriptor のパーサーは `ByteReader` の `Result` を必ず伝播する
- **`recover_record_length` は `verify_tag` を公開する代わりに設ける**。`parse` が
  本体解析で失敗すると、内部で検証済みだった `DescriptorTag` は呼び出し元に渡らない。
  `verify_tag` 自体を public にすると、タグ検証の呼び出し口が `parse` 経由と直接呼びの
  2 箇所に増え、`DescriptorFactory` の公開面を `parse` に絞る設計意図が崩れる。
  この情報を必要とするのは `DirectoryTreeBuilder`（ディレクトリ内の FID を連続して
  読むループ）だけであり、他の呼び出し元はいずれも 1 箇所の descriptor を 1 回読むだけで
  この情報を使わない

## FieldReader

**説明**: `descriptor.cpp`の匿名名前空間に置く、`DescriptorFactory`の各パーサーが
欄を読むためのクラス。`ByteReader`の`Result`を欄ごとに確かめる代わりに、最初の
失敗だけを覚えて読み出しを続け、パーサーは欄をすべて読んだ後で 1 回だけ失敗を
確かめる。

**責務**: `ByteReader`の読み出しを、descriptor の欄の型（`EntityId`・`ExtentAd`・
`Timestamp`等）の単位で提供し、最初の失敗を保持する。

**インターフェース**:
```cpp
class FieldReader {
 public:
  explicit FieldReader(ByteReader& reader) noexcept;

  std::uint8_t u8();
  std::uint16_t le16();
  std::uint32_t le32();
  std::uint64_t le64();
  std::vector<std::byte> bytes(std::size_t count);
  void seek(std::size_t offset);
  std::string dstring(std::size_t field_size);
  EntityId entity_id();
  ExtentAd extent_ad();
  LogicalBlockAddress lb_addr();
  LogicalBlockAddress long_ad_location();
  IcbTag icb_tag();
  std::string cs0(std::size_t byte_count);
  Timestamp timestamp();
  [[nodiscard]] const Error* error_if_failed() const noexcept;

 private:
  template <typename T>
  T take(const Result<T>& result, T fallback);

  void remember(const Error& error);

  template <std::size_t N>
  static void copy_into(std::array<std::uint8_t, N>& out, std::span<const std::byte> source);

  ByteReader& reader_;
  Result<void> status_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FieldReader`(コンストラクタ) | `public` | `reader`: 読み出し位置（所有しない） | - | - |
| `u8` | `public` | なし | `ByteReader::u8()`で読んだ値 | 読めなければ失敗を覚えて 0 を返す |
| `le16` | `public` | なし | `ByteReader::le16()`で読んだ値 | 同上 |
| `le32` | `public` | なし | `ByteReader::le32()`で読んだ値 | 同上 |
| `le64` | `public` | なし | `ByteReader::le64()`で読んだ値 | 同上 |
| `bytes` | `public` | `count`: 読むバイト数 | 読んだバイト列の複製 | 読めなければ失敗を覚えて空の列を返す |
| `seek` | `public` | `offset`: 移動先の絶対位置 | なし（`void`） | 範囲外なら失敗を覚え、位置を動かさない |
| `dstring` | `public` | `field_size`: dstring 領域の長さ | `OstaCompressedUnicode::decode_dstring`で復号した文字列 | 読めない・復号できなければ失敗を覚えて空文字列を返す |
| `cs0` | `public` | `byte_count`: CS0 欄の長さ | `OstaCompressedUnicode::decode_cs0`で復号した文字列 | 同上 |
| `entity_id` | `public` | なし | Flags（1 バイト）・Identifier（23 バイト）・Identifier Suffix（8 バイト）を読んだ`EntityId` | 途中で読めなければ失敗を覚え、読めなかった欄を 0 にした値を返す |
| `extent_ad` | `public` | なし | Extent Length・Extent Location（各 32 ビット）を読んだ`ExtentAd` | 同上 |
| `lb_addr` | `public` | なし | Logical Block Number（32 ビット）・Partition Reference Number（16 ビット）を読んだ`LogicalBlockAddress` | 同上 |
| `icb_tag` | `public` | なし | Prior Recorded Number of Direct Entries・Strategy Type・Strategy Parameter・Maximum Number of Entries・File Type・Parent ICB Location・Flags を読んだ`IcbTag`（Reserved の 1 バイトは読み飛ばす） | 同上 |
| `timestamp` | `public` | なし | Type and Time Zone・Year・Month・Day・Hour・Minute・Second・Centiseconds・Hundreds of Microseconds・Microseconds を読んだ`Timestamp` | 同上 |
| `long_ad_location` | `public` | なし | long_ad（16 バイト）のうち位置（`lb_addr`）だけ。Extent Length と Implementation Use は読み飛ばす | 同上 |
| `error_if_failed` | `public` | なし | 覚えた最初の失敗。失敗が無ければ`nullptr` | 失敗しない |
| `take` | `private` | `result`: `ByteReader`の読み出し結果。`fallback`: 失敗時に返す値 | 成功ならその値 | 失敗なら覚えて`fallback`を返す |
| `remember` | `private` | `error`: 失敗 | なし（`void`）。まだ失敗を覚えていなければ`error`を覚える | 失敗しない |
| `copy_into` | `private static` | `out`: 固定長の配列。`source`: 写すバイト列 | なし（`void`）。`out`と`source`の短い方の長さだけ写す | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `reader_` | `private` | 読み出し位置（所有しない） |
| `status_` | `private` | 最初の失敗。失敗が無ければ成功の値 |

**依存関係**: `ByteReader`、`OstaCompressedUnicode`

**設計上の要点**:
- 最初の失敗だけを覚える。後の失敗は最初の失敗が原因で起きたものであり、
  原因を示すのは最初の失敗だからである
- 失敗を`std::optional<Error>`ではなく`Result<void>`に持たせる。値の取り出しの
  事前条件の検査を`Result`側の 1 か所に置くためである
- `DescriptorFactory::verify_tag`もこのクラスで読む。長さを先に検査しないのは、
  足りなければ読み出しが失敗して`kTruncatedDescriptor`になるためであり、別に検査を
  置くと「ここから先の読み出しは失敗しない」という前提をコンパイラが確かめられない
  コメントで保証することになる

## ByteReader

**説明**: `ByteReader`はオンディスク構造を読み進めるカーソル。UDFのオンディスク値は
すべてリトルエンディアンで並び、`reinterpret_cast`も`memcpy`も使わずバイト単位で
組み立てる。**境界超過に`assert`を使わない**（読む対象はディスク由来であり、
壊れたディスクは想定内の入力。必ず`Result`で返す）。

**責務**: 境界チェック済みの読み出しを提供し、オンディスク構造の解析はこれを
通してのみ行わせる (F-07)。

**インターフェース**:
```cpp
class ByteReader {
 public:
  explicit ByteReader(std::span<const std::byte> data) noexcept;

  Result<std::uint8_t> u8();

  Result<std::uint16_t> le16();

  Result<std::uint32_t> le32();

  Result<std::uint64_t> le64();

  Result<std::span<const std::byte>> bytes(std::size_t count);

  Result<void> skip(std::size_t count);

  Result<void> seek(std::size_t offset);

  [[nodiscard]] std::size_t remaining() const noexcept;

  [[nodiscard]] std::size_t position() const noexcept;

  [[nodiscard]] std::size_t size() const noexcept;

 private:
  std::span<const std::byte> data_;
  std::size_t position_ = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `ByteReader`(コンストラクタ) | `public` | `data`: 読み出し対象のバイト列全体 | - | - |
| `u8`/`le16`/`le32`/`le64` | `public` | なし（現在位置から読む） | 読んだ値。位置をその分だけ進める | 残りが足りなければ`Error` |
| `bytes` | `public` | `count`: 切り出すバイト数 | 元のバイト列を指す`span`（コピーしない）。位置を`count`進める | 残りが足りなければ`Error` |
| `skip` | `public` | `count`: 進める量 | なし（`Result<void>`） | 残りが足りなければ位置を動かさず`Error` |
| `seek` | `public` | `offset`: 移動先の絶対位置 | なし（`Result<void>`）。末尾ちょうど（`offset == size()`）を認める | 範囲外なら`Error` |
| `remaining` | `public` | なし | 現在位置から末尾までのバイト数 | 失敗しない |
| `position` | `public` | なし | 先頭からの現在位置 | 失敗しない |
| `size` | `public` | なし | 読み出し対象全体のバイト数 | 失敗しない |
| `assemble_little_endian` | `-`（匿名名前空間） | `raw`: 読んだバイト列（8 バイト以下） | 末尾のバイトから先頭へ畳み込んで組み立てた値。`u8`〜`le64`がこれを使う | 失敗しない |
| `truncated` | `-`（匿名名前空間） | `requested`: 求めた位置または長さ。`available`: 残り | 両方の値を`detail`に持つ`kTruncatedDescriptor`の`Error` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `data_` | `private` | 構築時に受け取った読み出し対象のバイト列全体（所有しない） |
| `position_` | `private` | 現在の読み出し位置（先頭からのバイトオフセット） |

**依存関係**: なし

**設計上の要点**:
- `le16` 等は **バイト単位で組み立てる**。`reinterpret_cast` + `memcpy` による
  ホストエンディアン依存の読み出しを行わない(F-07 のビッグエンディアン環境での同一結果)
- 組み立ては`assemble_little_endian`の 1 か所だけで行う。幅ごとに書くと、組み立ての
  誤りが幅ごとに別々に生じうる

## FileIdentifierDescriptor

**説明**: ディレクトリ内の1エントリ(FID、Tag Id 257)を表す。名前と、指すICBの
位置を持つ。20個の`Descriptor`具象クラスの中で唯一、フィールドの機械的な
アクセサを超えた振る舞い(File Characteristicsビットの解釈)を持つため、
値型としてではなく独立したクラス詳細として扱う。

**責務**: File Characteristics欄のビットを解釈し、削除済み・ディレクトリ・
親を指すかをプレディケート関数として提供する。

**インターフェース**:
```cpp
class FileIdentifierDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 257;

  static constexpr std::uint8_t kCharacteristicExistence = 0x01;
  static constexpr std::uint8_t kCharacteristicDirectory = 0x02;
  static constexpr std::uint8_t kCharacteristicDeleted = 0x04;
  static constexpr std::uint8_t kCharacteristicParent = 0x08;
  static constexpr std::uint8_t kCharacteristicMetadata = 0x10;

  explicit FileIdentifierDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  [[nodiscard]] bool is_deleted() const noexcept {
    return (file_characteristics & kCharacteristicDeleted) != 0;
  }
  [[nodiscard]] bool is_directory() const noexcept {
    return (file_characteristics & kCharacteristicDirectory) != 0;
  }
  [[nodiscard]] bool is_parent() const noexcept {
    return (file_characteristics & kCharacteristicParent) != 0;
  }

  std::uint16_t file_version_number = 0;
  std::uint8_t file_characteristics = 0;
  LogicalBlockAddress icb;
  std::string file_identifier;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `tag_identifier` | `public` | なし | 固定値257 | 失敗しない |
| `accept` | `public` | `visitor`: 種別ごとの処理を実装したVisitor | なし（`void`） | 失敗しない |
| `is_deleted` | `public` | なし | Deletedビットが立っているか | 失敗しない |
| `is_directory` | `public` | なし | Directoryビットが立っているか | 失敗しない |
| `is_parent` | `public` | なし | Parentビットが立っているか（`".."`を表す。`file_identifier`は空） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `file_version_number` | `public` | ファイル版数。UDFでは常に1 |
| `file_characteristics` | `public` | File Characteristicsビット列。`is_deleted()`等が解釈する |
| `icb` | `public` | このFIDが指すファイル/ディレクトリのICB位置 |
| `file_identifier` | `public` | 復号済みの名前（UTF-8）。親FIDでは空 |

**依存関係**: なし

**設計上の要点**:
- `kCharacteristicExistence`/`kCharacteristicMetadata`ビットには対応する
  プレディケート関数を設けていない。`DirectoryTreeBuilder`・`append_child()`が
  現状これらを参照しないため

**Partition Map の記録** (`PartitionMapRecord`):

Partition Map は Type 1（物理）と Type 2（それ以外）に分かれ、Type 2 の 40 バイト目以降は
種別ごとに並びが違う。種別の解釈は `VolumeProbe` の責務とし、記録側は値をそのまま持つ。
40 バイト目以降の固有欄を読むのは Metadata Partition Map (`*UDF Metadata Partition`) だけである。
読み取り時点で Partition Type Identifier を見なければ
意味が決まらないため、このときだけ固有欄を埋める。Sparable Partition Map (`*UDF Sparable Partition`) は
非サポート (A-24) であり、識別子だけを記録して固有欄を読まない。
Metadata Partition Map の固有欄は 40 バイト目から順に `metadata_file_location` / `metadata_mirror_file_location` /
`metadata_bitmap_file_location` / `metadata_allocation_unit_size` /
`metadata_alignment_unit_size` / `metadata_flags`(Duplicate Metadata Flag はビット 0)
と並ぶ。マップ項目の並びは Logical Volume Descriptor の固定長部が終わる
440 バイト目 (`kLvdBaseSize`) から始まり、各マップの `length` 欄の値だけ進めて
次のマップを読む。

**Descriptor 具象クラス**:

| クラス | Tag Id |
|--------|--------|
| `PrimaryVolumeDescriptor` | 1 |
| `AnchorVolumeDescriptorPointer` | 2 |
| `VolumeDescriptorPointer` | 3 |
| `ImplementationUseVolumeDescriptor` | 4 |
| `PartitionDescriptor` | 5 |
| `LogicalVolumeDescriptor` | 6 |
| `UnallocatedSpaceDescriptor` | 7 |
| `TerminatingDescriptor` | 8 |
| `LogicalVolumeIntegrityDescriptor` | 9 |
| `FileSetDescriptor` | 256 |
| `FileIdentifierDescriptor` | 257 |
| `AllocationExtentDescriptor` | 258 |
| `IndirectEntry` | 259 |
| `TerminalEntry` | 260 |
| `FileEntry` | 261 |
| `ExtendedAttributeHeaderDescriptor` | 262 |
| `UnallocatedSpaceEntry` | 263 |
| `SpaceBitmapDescriptor` | 264 |
| `PartitionIntegrityEntry` | 265 |
| `ExtendedFileEntry` | 266 |

各具象クラスのコンストラクタは、検証済みのタグを`Descriptor`へ渡すだけである。上記以外の Tag Identifier の
descriptor は`UnknownDescriptor`になり、その`tag_identifier()`はタグの値をそのまま返す。

## OstaCompressedUnicode

**説明**: OSTA Compressed Unicode（CS0）の復号を担う。UDFの文字列はすべて
この形式で記録され、先頭1バイトが圧縮ID（8なら8bit符号位置の列、16なら
UTF-16BEの列）。状態を持たないため静的メンバ関数だけで構成する（非メンバ関数
ではなく型にまとめるのは、`repository-structure.md`がファイルと型の対応を
定めているため）。

**責務**: CS0形式（`decode_cs0`）とdstring形式（`decode_dstring`）の文字列を
UTF-8へ復号する。

**インターフェース**:
```cpp
// OSTA CS0 を UTF-8 へ復号する。
struct OstaCompressedUnicode {
  [[nodiscard]] static Result<std::string> decode_cs0(std::span<const std::byte> data);

  [[nodiscard]] static Result<std::string> decode_dstring(std::span<const std::byte> field);
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `decode_cs0` | `public static` | `data`: 圧縮IDから始まるバイト列 | 復号したUTF-8文字列。圧縮ID 254/255(削除済みファイル識別子の書き換え規約)は空文字列 | 254/255以外の未知の圧縮ID・16bitで奇数長・対にならないサロゲートは`kUnsupportedFormat` |
| `decode_dstring` | `public static` | `field`: dstring領域全体（末尾1バイトがCS0の長さを表す） | 復号したUTF-8文字列 | 長さバイトがない、または長さが領域に収まらない場合は`kTruncatedDescriptor` |
| `unsupported` | `-`（匿名名前空間） | `detail`: 説明 | `kUnsupportedFormat`の`Error` | 失敗しない |
| `truncated` | `-`（匿名名前空間） | `detail`: 説明 | `kTruncatedDescriptor`の`Error` | 失敗しない |
| `decode_eight_bit` | `-`（匿名名前空間） | `body`: 圧縮IDの後ろのバイト列 | 1 バイトを 1 つの符号位置として UTF-8 にした文字列 | 失敗しない |
| `decode_sixteen_bit` | `-`（匿名名前空間） | `body`: 同上 | 2 バイトずつビッグエンディアンで読み、サロゲートの対を組み合わせて UTF-8 にした文字列 | 奇数長、または対にならないサロゲートは`kUnsupportedFormat` |
| `read_be16` | `-`（匿名名前空間） | `body`: バイト列。`offset`: 位置 | `offset`から 2 バイトをビッグエンディアンで読んだ値 | 失敗しない（範囲は呼び出し側が確かめる） |
| `combine_surrogates` | `-`（匿名名前空間） | `body`: バイト列。`offset`: 上位サロゲートの次の位置（読んだ分だけ進める）。`high`: 上位サロゲート | 上位と、続く下位サロゲートを組み合わせた符号位置 | 続きが無い、または続きが下位サロゲートでなければ`kUnsupportedFormat` |
| `is_high_surrogate` | `-`（匿名名前空間） | `unit`: UTF-16 の 1 単位 | 上位サロゲート（D800h〜DBFFh）なら`true` | 失敗しない |
| `is_low_surrogate` | `-`（匿名名前空間） | `unit`: UTF-16 の 1 単位 | 下位サロゲート（DC00h〜DFFFh）なら`true` | 失敗しない |
| `append_utf8` | `-`（匿名名前空間） | `out`: 積み先。`point`: 符号位置 | なし（`void`）。`point`の大きさに応じて 1〜4 バイトの UTF-8 を積む | 失敗しない |
| `utf8_continuation_byte` | `-`（匿名名前空間） | `value`: 符号位置。`shift`: 取り出す 6 ビットの位置 | `value`を`shift`だけ右へずらした下位 6 ビットに 80h を足した、UTF-8 の後続バイト | 失敗しない |

**フィールド一覧**: なし(データメンバを持たない。全メソッドが`static`)

**依存関係**: なし

**設計上の要点**:
- 不正な圧縮 ID・対にならないサロゲートペアは `kUnsupportedFormat` を返す。
  例外を投げない (F-07)。この場合、名前を復号できなかった当該 FID 1 件だけが
  `DirectoryTreeBuilder`によって除外され(`FailureAction::kExcluded`)、
  タグが検証できる限りディレクトリの残りの列挙は続く(F-04。詳細は
  [functional-design-udf-tree.md](functional-design-udf-tree.md)「DirectoryTreeBuilder」節を参照)
- **圧縮ID 254/255が空文字列になる規則は、ファイル識別子の名前だけでなく、
  `decode_cs0`を経由するすべてのCS0欄(`dstring`が使うボリューム識別子・
  Logical Volume Identifier・File Set Identifier、および`decode_pathname`が使う
  シンボリックリンクのPath Component)に一律で適用する**。規格はこれらの欄に
  254/255の出現を認めていない(削除ビットが1のファイル識別子だけに限る)ため、
  規格違反の媒体でだけ起こりうる。それでもエラーにしないのは、失敗にすると
  descriptor 全体の解析が失敗し、Logical Volume Descriptor 等では媒体そのものがマウント
  不能になりうるためである。Path Componentでは該当要素が空になり、前後の
  要素だけを連結したパスとして復元される
- dstring の有効長が領域長を超える場合は棄却し、`ParseFailureLog` へ記録する

## 共有ユーティリティ: crc_ccitt / pathname

**説明**: `crc_ccitt`はDescriptor Tag の Descriptor CRC に使う CRC-CCITT。256エントリの表を
`consteval`で作り、実行時は1バイト1回の索引で済ませる。`pathname.hpp`の
`decode_pathname()`はシンボリックリンクのPath Component列をPOSIXのパス
文字列へ復元する（解決は行わない。詳細は
[functional-design-algorithms.md](functional-design-algorithms.md)
「6. シンボリックリンクの Pathname 復元」を参照）。

**責務**: descriptor 検証と文字列復元のうち、特定のクラスに属さない処理をまとめる。

```cpp
// CRC-CCITT (x^16 + x^12 + x^5 + 1、初期値 0)。適用箇所は本書「説明」を参照。
[[nodiscard]] std::uint16_t crc_ccitt(std::span<const std::byte> data) noexcept;

struct PathComponentHeader {
  std::uint8_t component_type = 0;
  std::uint8_t id_length = 0;
  std::uint16_t file_version = 0;
};

[[nodiscard]] Result<PathComponentHeader> read_component_header(ByteReader& reader);

// シンボリックリンクのPath Component列をPOSIXのパス文字列へ復元する。
[[nodiscard]] Result<std::string> decode_pathname(std::span<const std::byte> raw);
```

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `crc_ccitt` | `data`: CRC対象のバイト列（descriptor 本体。タグ16バイトは含まない） | 計算したCRC値 | 失敗しない |
| `make_table`（匿名名前空間） | なし | 256 エントリの索引表。`consteval`のため実行時には呼べない | 失敗しない |
| `table_entry`（匿名名前空間） | `index`: 索引 | 索引表の`index`番目の値 | 失敗しない |
| `decode_pathname` | `raw`: Path Componentの列 | 復元したPOSIXのパス文字列 | Component Type 1と未知の型は`kUnsupportedPathComponent`、Component Identifierが残りのバイト数に収まらなければ`kTruncatedDescriptor` |
| `read_component_header` | `reader`: Path Component の先頭を指す読み出し位置 | Component Type・Length of Component Identifier・Component File Version Number（`PathComponentHeader`）。読んだ 4 バイトだけ進める | 4 バイトに満たなければ`kTruncatedDescriptor`。`decode_pathname`はこの失敗を列の終わりとして扱う |
| `append_component`（匿名名前空間） | `path`: 組み立て中のパス。`name`: 継ぎ足す要素 | なし（`void`）。`path`が空でも`/`で終わってもいなければ`/`を補ってから`name`を継ぎ足す（Component Type 2 の直後に`//`が並ばないようにする） | 失敗しない |

**依存関係**: `decode_pathname`は`OstaCompressedUnicode::decode_cs0`(要素名の復号)と`ByteReader`に依存する

**設計上の要点**:
- `crc_ccitt` を非メンバ関数にするのは、`DescriptorFactory` の状態に依存せず、
  既知ベクタと 1 対 1 で照合できるようにするためである
- 索引表を`consteval`の`make_table`で作るのは、表の生成コードを実行ファイルに残さず、
  構造カバレッジの対象から外すためである
