# 機能設計書: UDF レイヤー（descriptor と文字列の解析と書き出し）

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
UDF レイヤーのうち、descriptor・文字列のバイト列を値へ解釈する部品と、値からバイト列へ書き出す部品（どちらも I/O を行わない）の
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
| `parse_implementation_use_volume` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `ImplementationUseVolumeDescriptor`。Volume Descriptor Sequence Number・Implementation Identifier・Logical Volume Identifier（dstring。LVI Charset は読み飛ばす）・LV Info の Implementation Identifier | 範囲を超える読み出しは`kTruncatedDescriptor`。Logical Volume Identifier を復号できなければその`Error` |
| `parse_partition` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `PartitionDescriptor`。Volume Descriptor Sequence Number・Partition Flags・Partition Number・Partition Contents・Partition Contents Use（128 バイトのまま）・Access Type・Partition Starting Location・Partition Length・Implementation Identifier。Partition Contents Use の先頭の Partition Header Descriptor から、Unallocated Space Table（0 バイト目）と Unallocated Space Bitmap（8 バイト目）の short_ad の Extent Length を読み直して`unallocated_space_table_length`・`unallocated_space_bitmap_length`に入れ（記録できるかの判定に使う）、Unallocated Space Bitmap の Extent Position（12 バイト目）を`unallocated_space_bitmap_position`に入れる（空き領域を読むのに使う） | 範囲を超える読み出しは`kTruncatedDescriptor` |
| `parse_logical_volume` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `LogicalVolumeDescriptor`。Volume Descriptor Sequence Number・Logical Volume Identifier（dstring）・Logical Block Size・Domain Identifier・File Set の位置・Map Table Length・Number of Partition Maps・Implementation Identifier・Integrity Sequence Extent と、`read_partition_maps`で読んだ Partition Map | 範囲を超える読み出しは`kTruncatedDescriptor`。Logical Volume Identifier を復号できなければその`Error`。`read_partition_maps`の失敗（件数が`kMaxPartitionMaps`を超える、Length が 2 未満で`kUnsupportedFormat`） |
| `parse_unallocated_space` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `UnallocatedSpaceDescriptor`。Volume Descriptor Sequence Number・Number of Allocation Descriptors と、その数の extent_ad | 範囲を超える読み出しは`kTruncatedDescriptor`。件数が`kMaxAllocationDescriptors`を超えれば`kUnsupportedFormat` |
| `parse_terminating` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `TerminatingDescriptor`。本体に値を持たないため何も読まない | 失敗しない |
| `parse_logical_volume_integrity` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `LogicalVolumeIntegrityDescriptor`。Recording Date and Time・Integrity Type・Next Integrity Extent・Next Unique ID・Number of Partitions・Length of Implementation Use と、`read_uint32_table`で読む Free Space Table・Size Table、`read_lvid_implementation_use`で読む Implementation Use | 範囲を超える読み出しは`kTruncatedDescriptor`。Number of Partitions が`kMaxPartitions`を超えれば`kUnsupportedFormat` |
| `parse_file_set` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `FileSetDescriptor`。Recording Date and Time・File Set Number・File Set Descriptor Number・Logical Volume Identifier（dstring）・File Set Identifier（dstring）・Root Directory ICB の位置・Domain Identifier・System Stream Directory ICB の位置（Interchange Level 等と Next Extent は読み飛ばす） | 範囲を超える読み出しは`kTruncatedDescriptor`。2 つの dstring のどちらかを復号できなければその`Error` |
| `parse_file_identifier` | `-`（匿名名前空間） | `tag`: 検証済みのタグ。`reader`: descriptor の先頭を指す読み出し位置 | `FileIdentifierDescriptor`。File Version Number・File Characteristics・ICB の位置と UDF Unique ID、Implementation Use を読み飛ばした後ろの File Identifier（CS0） | 範囲を超える読み出しは`kTruncatedDescriptor`。File Identifier を復号できなければその`Error` |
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
| `compute_tag_checksum` | `public`（非メンバ関数） | `tag`: タグの 16 バイト | タグ 16 バイトのうち 5 バイト目（Tag Checksum 自身）を除く 15 バイトの和の下位 8 ビット | 失敗しない |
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
  template <std::size_t N>
  void fill(std::array<std::uint8_t, N>& out);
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
| `fill` | `public` | `out`: 固定長の配列 | なし（`void`）。`out`の長さだけ`bytes()`で読んで`copy_into()`で入れる | 読めなければ失敗を覚え、`out`を変えない |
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
  std::uint32_t icb_unique_id = 0;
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
| `icb_unique_id` | `public` | ICB の`long_ad`の Implementation Use にある UDF Unique ID |
| `file_identifier` | `public` | 復号済みの名前（UTF-8）。親FIDでは空 |

**依存関係**: なし

**設計上の要点**:
- `kCharacteristicExistence`/`kCharacteristicMetadata`ビットには対応する
  プレディケート関数を設けていない。`kCharacteristicExistence`は、`append_child()`が隠しファイルかを決めるときと、
  `MetadataCommitter`が書くときに、定数で見る。`kCharacteristicMetadata`はどこも参照しない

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

**説明**: OSTA Compressed Unicode（CS0）の復号と符号化を担う。UDFの文字列はすべて
この形式で記録され、先頭1バイトが圧縮ID（8なら8bit符号位置の列、16なら
UTF-16BEの列）。状態を持たないため静的メンバ関数だけで構成する（非メンバ関数
ではなく型にまとめるのは、`repository-structure.md`がファイルと型の対応を
定めているため）。

**責務**: CS0形式（`decode_cs0`）とdstring形式（`decode_dstring`）の文字列を
UTF-8へ復号する。UTF-8 の文字列を CS0形式（`encode_cs0`）とdstring形式（`encode_dstring`）へ符号化する。

**インターフェース**:
```cpp
// OSTA CS0 を UTF-8 へ復号する。
struct OstaCompressedUnicode {
  [[nodiscard]] static Result<std::string> decode_cs0(std::span<const std::byte> data);

  [[nodiscard]] static Result<std::string> decode_dstring(std::span<const std::byte> field);

  [[nodiscard]] static Result<std::vector<std::byte>> encode_cs0(std::string_view text);

  [[nodiscard]] static Result<std::vector<std::byte>> encode_dstring(std::string_view text,
                                                                     std::size_t field_size);
};

// osta_compressed_unicode.cpp の匿名名前空間
struct Utf8Point {
  char32_t value = 0;
  std::size_t length = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `decode_cs0` | `public static` | `data`: 圧縮IDから始まるバイト列 | 復号したUTF-8文字列。圧縮ID 254/255(削除済みファイル識別子の書き換え規約)は空文字列 | 254/255以外の未知の圧縮ID・16bitで奇数長・対にならないサロゲートは`kUnsupportedFormat` |
| `decode_dstring` | `public static` | `field`: dstring領域全体（末尾1バイトがCS0の長さを表す） | 復号したUTF-8文字列 | 長さバイトがない、または長さが領域に収まらない場合は`kTruncatedDescriptor` |
| `encode_cs0` | `public static` | `text`: UTF-8 の文字列 | CS0 のバイト列。符号位置がすべて FFh 以下なら圧縮 ID 8、それ以外は圧縮 ID 16（FFFFh を超えるものはサロゲートの対）。空なら空のバイト列 | 不正な UTF-8 と、CS0 に無い文字（U+FEFF・U+FFFE）は`kInvalidOption` |
| `encode_dstring` | `public static` | `text`: UTF-8 の文字列。`field_size`: 領域の大きさ | `field_size`バイトの領域。CS0 を先頭に詰め、最後のバイトに CS0 の長さを書く | 不正な UTF-8、CS0 に無い文字（U+FEFF・U+FFFE）、CS0 が`field_size`以上、または CS0 が 255 バイトを超えれば`kInvalidOption` |
| `invalid_text` | `-`（匿名名前空間） | `detail`: 説明 | `kInvalidOption`の`Error` | 失敗しない |
| `utf8_sequence_length` | `-`（匿名名前空間） | `lead`: UTF-8 の先頭バイト | 1 文字のバイト数（1〜4） | 先頭バイトとして使えなければ 0 |
| `next_utf8_point` | `-`（匿名名前空間） | `text`: UTF-8 の文字列。`offset`: 位置 | `offset`の符号位置とそのバイト数（`Utf8Point`） | 先頭バイトの誤り、途中で終わる、後続バイトの誤り、冗長な表現、サロゲートの範囲、10FFFFh を超えるものは`std::nullopt` |
| `decode_utf8` | `-`（匿名名前空間） | `text`: UTF-8 の文字列 | 符号位置の列 | 不正な UTF-8 と、CS0 に無い文字（U+FEFF・U+FFFE）は`invalid_text()` |
| `append_be16` | `-`（匿名名前空間） | `out`: 積み先。`unit`: UTF-16 の 1 単位 | なし（`void`）。ビッグエンディアンで積む | 失敗しない |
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

## DescriptorWriter

**説明**: ボリューム構造とファイル構造の descriptor を、解析処理と同じ値の型からバイト列へ書き出す。論理フォーマットが使う。
入力の型が持たない固定の値と、書き出す内容から決まる値は、本クラスが決める。

**責務**: Volume Recognition Sequence と、ボリューム構造とファイル構造の descriptor の書き出し。`short_ad`・`long_ad`の書き出し。Tag Checksum と Descriptor CRC の計算。

**インターフェース**:
```cpp
enum class VolumeStructureId : std::uint8_t { kBea01, kNsr03, kTea01 };

class DescriptorWriter {
 public:
  [[nodiscard]] static std::vector<std::byte> write_volume_structure(VolumeStructureId identifier);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const PrimaryVolumeDescriptor& descriptor);
  [[nodiscard]] static std::vector<std::byte> write(const AnchorVolumeDescriptorPointer& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const ImplementationUseVolumeDescriptor& descriptor);
  [[nodiscard]] static std::vector<std::byte> write(const PartitionDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const LogicalVolumeDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const UnallocatedSpaceDescriptor& descriptor);
  [[nodiscard]] static std::vector<std::byte> write(const TerminatingDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const LogicalVolumeIntegrityDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const FileSetDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const FileIdentifierDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const FileEntry& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const ExtendedFileEntry& descriptor);
  [[nodiscard]] static std::vector<std::byte> write_attribute_icb(
      const ExtendedFileEntry& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const SpaceBitmapDescriptor& descriptor);
  [[nodiscard]] static std::vector<std::byte> write_short_ad(std::uint32_t extent_length, std::uint32_t extent_position);
  [[nodiscard]] static std::vector<std::byte> write_long_ad(std::uint32_t extent_length, const LogicalBlockAddress& location);
};

// descriptor_writer.cpp の匿名名前空間。位置を指定して書き、失敗を覚える
class FieldWriter {
 public:
  explicit FieldWriter(std::size_t descriptor_size, std::size_t max_size = kMaxCrcCoveredSize);
  void u8(std::size_t offset, std::uint8_t value);
  void le16(std::size_t offset, std::uint16_t value);
  void le32(std::size_t offset, std::uint32_t value);
  void le64(std::size_t offset, std::uint64_t value);
  void bytes(std::size_t offset, std::span<const std::byte> value, std::size_t field_size);
  void dstring(std::size_t offset, std::string_view text, std::size_t field_size);
  void charspec(std::size_t offset);
  void entity_id(std::size_t offset, const EntityId& value);
  void extent_ad(std::size_t offset, const ExtentAd& value);
  void lb_addr(std::size_t offset, const LogicalBlockAddress& value);
  void timestamp(std::size_t offset, const Timestamp& value);
  void icb_tag(std::size_t offset, const IcbTag& value);
  void long_ad(std::size_t offset, std::uint32_t extent_length, const LogicalBlockAddress& location);
  void fail(std::string detail);
  [[nodiscard]] const Error* error_if_failed() const noexcept;
  [[nodiscard]] std::vector<std::byte> finish(TagId identifier, const DescriptorTag& tag);
  [[nodiscard]] std::vector<std::byte> finish_unpadded(TagId identifier, const DescriptorTag& tag);
  [[nodiscard]] std::vector<std::byte> finish_with_crc_length(TagId identifier, const DescriptorTag& tag, std::uint16_t crc_length);
  [[nodiscard]] std::vector<std::byte> take();

 private:
  void fill_tag(TagId identifier, const DescriptorTag& tag, std::uint16_t crc_length);
  [[nodiscard]] std::vector<std::byte> padded();

  std::vector<std::byte> data_;
  Result<void> status_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `write_volume_structure` | `public static` | `identifier`: Standard Identifier（`BEA01`・`NSR03`・`TEA01`） | 1 論理ブロックの Volume Structure Descriptor（Structure Type 0、Structure Version 1） | 失敗しない |
| `standard_identifier` | `-`（匿名名前空間） | `identifier`: 種類 | Standard Identifier の 5 文字 | 失敗しない |
| `write`（`PrimaryVolumeDescriptor`） | `public static` | `descriptor`: 書く値 | 大きさ 512 の descriptor。Interchange Level 2、Maximum Interchange Level 3、Character Set List と Maximum は 1（CS0）、Flags は 1、Descriptor Character Set と Explanatory Character Set は`charspec()`。| `volume_identifier`が収まらなければ`encode_dstring()`の`Error`。`volume_set_identifier`が`is_valid_volume_set_identifier()`を満たさなければ`kInvalidOption` |
| `write`（`AnchorVolumeDescriptorPointer`） | `public static` | 同上 | 大きさ 512 の descriptor | 失敗しない |
| `write`（`ImplementationUseVolumeDescriptor`） | `public static` | 同上 | 大きさ 512 の descriptor。LVI Charset は`charspec()` | `logical_volume_identifier`が収まらなければ`encode_dstring()`の`Error` |
| `write`（`PartitionDescriptor`） | `public static` | 同上 | 大きさ 512 の descriptor。Partition Header は`partition_contents_use`から書き、`unallocated_space_table_length`・`unallocated_space_bitmap_length`・`unallocated_space_bitmap_position`は読まない | 失敗しない |
| `write`（`LogicalVolumeDescriptor`） | `public static` | 同上 | 大きさ 440 + Map Table Length の descriptor。Descriptor Character Set は`charspec()`、Number of Partition Maps と Map Table Length は`partition_maps`から決める（`number_of_partition_maps`・`map_table_length`は見ない）。File Set Descriptor の`long_ad`の Extent Length は`logical_block_size` | `logical_volume_identifier`が収まらなければ`encode_dstring()`の`Error`。1 論理ブロックを超えるか、Partition Map が`kMaxPartitionMaps`を超えるか、`is_writable_partition_map()`を満たさなければ`kInvalidOption` |
| `write`（`UnallocatedSpaceDescriptor`） | `public static` | 同上 | 大きさ 24 + 8 × 個数の descriptor。個数は`allocation_descriptors`から決める | 1 論理ブロックを超えれば`kInvalidOption` |
| `write`（`TerminatingDescriptor`） | `public static` | 同上 | 大きさ 512 の descriptor | 失敗しない |
| `is_valid_volume_set_identifier` | `-`（匿名名前空間） | `field`: Volume Set Identifier | 128 バイトちょうどで`decode_dstring()`が成功すれば真 | 失敗しない |
| `is_writable_partition_map` | `-`（匿名名前空間） | `record`: Partition Map | Type 1 か、Type 2 で識別子が`kMetadataPartitionIdentifier`なら真 | 失敗しない |
| `write`（`LogicalVolumeIntegrityDescriptor`） | `public static` | 同上 | 大きさ 80 + 8 × partition の数 + Implementation Use の長さの descriptor。partition の数は`free_space_table`から、Implementation Use の長さは`has_implementation_use`から（真なら 46、偽なら 0）決める。Size Table は`size_table`から書く | 1 論理ブロックを超えるか、`size_table`の個数が`free_space_table`と異なるか、partition の数が`kMaxPartitions`を超えれば`kInvalidOption` |
| `write`（`FileSetDescriptor`） | `public static` | 同上 | 大きさ 512 の descriptor。Interchange Level 3、Maximum Interchange Level 3、Character Set List と Maximum は 1（CS0）、Logical Volume Identifier Character Set と File Set Character Set は`charspec()`。Root Directory ICB の Extent Length は 2048、System Stream Directory ICB の Extent Length は`icb_extent_length()` | `logical_volume_identifier`・`file_set_identifier`が収まらなければ`encode_dstring()`の`Error`。`root_directory_icb`が (0, 0) なら`kInvalidOption` |
| `write`（`FileIdentifierDescriptor`） | `public static` | 同上 | 大きさ 38 + CS0 の長さを 4 の倍数へ切り上げた descriptor。論理ブロックの倍数へ埋めない。ディレクトリの内容はこれを並べて作るからである。ICB の Extent Length は 2048、Length of Implementation Use は 0。`icb_unique_id`は位置 32 に書く | `file_identifier`が不正なら`encode_cs0()`の`Error`。CS0 が 255 バイトを超える、`file_version_number`が 1 でない、`icb`が (0, 0)、削除のビットが立っている、名前が空で親でなければ`kInvalidOption`。削除の FID は ICB をゼロにし Compression ID を書き換える形が定められており、今はその形を作らない |
| `write`（`FileEntry`） | `public static` | 同上 | 大きさ 176 + Extended Attributes + Allocation Descriptors の descriptor。Length of Extended Attributes と Length of Allocation Descriptors は`extended_attributes`・`allocation_descriptors_or_embedded_data`から決める。Extended Attribute ICB の Extent Length は`icb_extent_length()` | 1 論理ブロックを超えれば`kInvalidOption`。ICB を読む処理が 1 論理ブロックしか読まないためである。`check_allocation()`の失敗 |
| `write_attribute_icb` | `public static` | `descriptor`: Extended Attribute ICB の Extended File Entry（`attribute_icb_entry()`が組む） | `write`（`ExtendedFileEntry`）と同じ配置の descriptor。Allocation Descriptor と ICB Tag の組み合わせを確かめない（`check_allocation()`を呼ばない）。呼び出し側が`long_ad`の列と ICB Tag を組むので食い違わず、内容は 256 KiB までで大きさの上限にも届かないため、失敗する入力が無い | 失敗しない |
| `write_extended_entry_fields` | `-`（匿名名前空間） | `fields`: 書き込み先。`descriptor`: 書く値 | なし（`void`）。`write`（`ExtendedFileEntry`）と`write_attribute_icb`が共有する欄の書き込み | 失敗しない |
| `write`（`ExtendedFileEntry`） | `public static` | 同上 | 大きさ 216 + Extended Attributes + Allocation Descriptors の descriptor。長さの決め方は`FileEntry`と同じ。Extended Attribute ICB と Stream Directory ICB の Extent Length は`icb_extent_length()` | `FileEntry`と同じ |
| `write`（`SpaceBitmapDescriptor`） | `public static` | 同上 | 大きさ 24 + ビットマップの descriptor。Number of Bytes は`bitmap`の大きさから決める。Descriptor CRC Length は 8。ビットマップを更新するたびに全体の CRC を計算し直さなくて済む値である | Number of Bits が Number of Bytes と合わない（`(number_of_bits + 7) / 8`が異なる）か、`bitmap`が`kMaxBitmapBytes`を超えれば`kInvalidOption` |
| `write_short_ad` | `public static` | `extent_length`: Extent Type を含む Extent Length。`extent_position`: partition の中の位置 | 8 バイトの`short_ad` | 失敗しない |
| `write_long_ad` | `public static` | `extent_length`: Extent Type を含む Extent Length。`location`: 位置 | 16 バイトの`long_ad`。Implementation Use は 0 | 失敗しない |
| `icb_extent_length` | `-`（匿名名前空間） | `location`: ICB の位置 | (0, 0) なら 0（ICB が無い）、それ以外は 2048 | 失敗しない |
| `le32_at` | `-`（匿名名前空間） | `data`: バイト列。`offset`: 位置 | リトルエンディアンの 32 ビット値 | 失敗しない |
| `covers_information_length` | `-`（匿名名前空間） | `descriptors`: Allocation Descriptor の列。`entry_size`: 1 項目の大きさ。`information_length`: Information Length | 項目の大きさの倍数で、Extent Type 3（継続）を含まず、Extent Length の下位 30 ビットの和が`information_length`以上なら真。Allocation Extent Descriptor を書かないので継続を拒む。和が大きいのは予約で正しい | 失敗しない |
| `is_valid_allocation` | `-`（匿名名前空間） | `flags`: ICB Flags。`information_length`: Information Length。`logical_blocks_recorded`: Logical Blocks Recorded。`allocation`: Allocation Descriptors | `short_ad`・`long_ad`は`covers_information_length()`。埋め込みは大きさが`information_length`と一致し`logical_blocks_recorded`が 0。それ以外の種類は偽 | 失敗しない |
| `check_allocation` | `-`（匿名名前空間） | `fields`: 書き込み先。ほかは`is_valid_allocation()`と同じ | なし（`void`） | `is_valid_allocation()`が偽なら失敗を覚える |
| `write_entry_head` | `-`（匿名名前空間。テンプレート） | `fields`: 書き込み先。`entry`: `FileEntry`か`ExtendedFileEntry` | なし（`void`）。ICB Tag から Information Length まで。どちらも同じ位置にある | 失敗しない |
| `write_entry_tail` | `-`（匿名名前空間。テンプレート） | `fields`: 書き込み先。`entry`: 同上。`offset`: Implementation Identifier の位置 | なし（`void`）。Implementation Identifier から Allocation Descriptors まで | 失敗しない |
| `write_partition_map` | `-`（匿名名前空間） | `fields`: 書き込み先。`offset`: 位置。`record`: 書く値 | 書いた長さ。`type`が 1 なら長さ 6 の Type 1、それ以外は長さ 64 の Metadata Partition Map | 失敗しない |
| `partition_map_length` | `-`（匿名名前空間） | `record`: Partition Map | Type 1 は 6、それ以外は 64 | 失敗しない |
| `partition_map_table_length` | `-`（匿名名前空間） | `maps`: Partition Map の列 | `partition_map_length()`の和（Map Table Length） | 失敗しない |
| `finished` | `-`（匿名名前空間） | `fields`: 書き終えた`FieldWriter`。`identifier`/`tag`: `finish()`へ渡す値 | `finish()`の結果 | `fields`が失敗を覚えていればその`Error` |
| `FieldWriter()`（コンストラクタ） | `-`（匿名名前空間） | `descriptor_size`: descriptor の大きさ。`max_size`: 上限。既定は Descriptor CRC Length（大きさ − 16）が FFFFh に収まる大きさ | ゼロで埋めた`descriptor_size`バイトを持つ | `descriptor_size`が`max_size`を超えれば失敗を覚える |
| `FieldWriter::u8`〜`le64` | `-`（匿名名前空間） | `offset`: 位置。`value`: 値 | なし（`void`）。リトルエンディアンで書く | 失敗しない |
| `FieldWriter::bytes` | `-`（匿名名前空間） | `offset`: 位置。`value`: バイト列。`field_size`: フィールドの大きさ | なし（`void`）。`value`を`field_size`で切って写す | 失敗しない |
| `FieldWriter::dstring` | `-`（匿名名前空間） | `offset`: 位置。`text`: UTF-8 の文字列。`field_size`: フィールドの大きさ | なし（`void`）。`encode_dstring()`の結果を写す | 失敗を覚える |
| `FieldWriter::charspec` | `-`（匿名名前空間） | `offset`: 位置 | なし（`void`）。CS0 の charspec（Character Set Type 0、`OSTA Compressed Unicode`）を書く | 失敗しない |
| `FieldWriter::long_ad` | `-`（匿名名前空間） | `offset`: 位置。`extent_length`: Extent Length。`location`: 位置 | なし（`void`）。Implementation Use は書かない | 失敗しない |
| `FieldWriter::fail` | `-`（匿名名前空間） | `detail`: 説明 | なし（`void`）。`kInvalidOption`の失敗を覚える | - |
| `FieldWriter::entity_id`・`extent_ad`・`lb_addr`・`timestamp`・`icb_tag` | `-`（匿名名前空間） | `offset`: 位置。`value`: 値 | なし（`void`）。それぞれの配置で書く | 失敗しない |
| `FieldWriter::error_if_failed` | `-`（匿名名前空間） | なし | 覚えた失敗 | 無ければ`nullptr` |
| `FieldWriter::finish` | `-`（匿名名前空間） | `identifier`: Tag Identifier。`tag`: Serial Number・Tag Location の値 | Tag を埋めて（CRC Length は descriptor の大きさ − 16、CRC は`crc_ccitt()`、最後に`compute_tag_checksum()`）、論理ブロックの倍数へゼロで埋めたバイト列 | 失敗しない |
| `FieldWriter::finish_unpadded` | `-`（匿名名前空間） | `finish()`と同じ | Tag を埋めたバイト列。論理ブロックの倍数へ埋めない | 失敗しない |
| `FieldWriter::finish_with_crc_length` | `-`（匿名名前空間） | `finish()`と同じ。`crc_length`: Descriptor CRC Length | Tag を埋めて（CRC は Tag の直後から`crc_length`バイト）、論理ブロックの倍数へゼロで埋めたバイト列 | 失敗しない |
| `FieldWriter::take` | `-`（匿名名前空間） | なし | 書いたバイト列。Tag を埋めない | 失敗しない |
| `FieldWriter::fill_tag` | `private` | `identifier`/`tag`: `finish()`と同じ。`crc_length`: Descriptor CRC Length | なし（`void`）。Tag を埋める | 失敗しない |
| `FieldWriter::padded` | `private` | なし | 論理ブロックの倍数へゼロで埋めたバイト列 | 失敗しない |

**フィールド一覧**（`FieldWriter`）:

| フィールド | アクセス | 意味 |
|---|---|---|
| `data_` | `private` | 書いている descriptor |
| `status_` | `private` | 覚えた失敗 |

**依存関係**: `Descriptor` 階層 / `OstaCompressedUnicode` / `crc_ccitt` / `compute_tag_checksum`

**設計上の要点**:
- **解析処理と同じ値の型を入力にする**。同じ descriptor の表現を 2 つ持たないためである
- **内容から決まる値は入力を見ない**（Descriptor Version（3）、Partition Map の数と長さ、extent の個数、partition の数、Implementation Use の長さ、Allocation Descriptors と Extended Attributes の長さ、File Identifier の長さ、ビットマップの大きさ、CRC Length、Tag Identifier）。呼び出し側が食い違う値を渡せないようにするためである
- 書き出せる Partition Map は Type 1 と Metadata Partition Map に限る。論理フォーマットが作るのはこの 2 つだけである
- 大きさが 512 に固定で文字列を持たない descriptor は`vector`を返す。失敗する要因が無いためである。それ以外は`Result`を返す

## xattr_space（`xattr_space.hpp`）

**説明**: Extended Attributes Space のバイト列を、xattr の設定・削除に合わせて組み直す非メンバ関数と、Extended Attribute ICB の Extended File Entry を作る関数（F-28）。I/O を持たない。
`XattrEditor`（functional-design-fs.md）が空間を作り、`MetadataCommitter`（functional-design-udf-tree.md）が記録する位置を入れる。

**責務**: `*rurifs Linux XATTR` の属性を足し・置き換え・除き、ほかの実装が書いた属性はバイト列のまま残す。UDF が定める属性の並びと Header の位置の欄を作る。

**インターフェース**:
```cpp
inline constexpr std::size_t kExtendedFileEntryHeadBytes = 216;

struct AttributePiece {
  LogicalBlockAddress location;
  std::uint32_t length = 0;
};

[[nodiscard]] std::vector<std::byte> encode_xattr_attribute(std::string_view name,
                                                            std::span<const std::byte> value);
[[nodiscard]] Result<ExtendedAttributeSpaces> with_xattr(
    const ExtendedAttributeSpaces& spaces, std::string_view name,
    std::optional<std::span<const std::byte>> value, std::size_t embedded_room);
[[nodiscard]] Result<std::optional<std::vector<std::byte>>> find_xattr_value(
    std::span<const std::byte> space, std::string_view name);
[[nodiscard]] ExtendedAttributeSpaces new_xattr_spaces(std::span<const XattrEntry> entries,
                                                       std::size_t embedded_room);
void stamp_attribute_header(std::span<std::byte> space, std::uint32_t location) noexcept;
[[nodiscard]] std::vector<std::byte> attribute_icb_entry(
    std::uint32_t entry_block, std::span<const AttributePiece> pieces, const Timestamp& recorded);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `encode_xattr_attribute` | `public` | `name`/`value`: xattr の名前と値 | `*rurifs Linux XATTR` の Implementation Use Extended Attribute（Subtype 1。Implementation Use はヘッダチェックサム・名前長・値長・名前・値）。全体を 4 の倍数に揃える | 失敗しない |
| `with_xattr` | `public` | `spaces`: 今の 2 つの空間。`name`: 名前。`value`: 値（無ければ除く）。`embedded_room`: embedded 側の空間に許す大きさ | 組み直した 2 つの空間。両方から名前が`name`の`*rurifs Linux XATTR`を除き、`value`があれば属性を作って embedded 側に足し、`arranged()`した大きさが`embedded_room`を超えれば icb 側に足す。属性が 1 つも無い空間は空 | 属性の長さが空間の中の位置を決められない（`kUnsupportedFormat`）。2 つの空間の合計が`kMaxExtendedAttributeBytes`を超える（`kTooBig`）。値を足すとき、どちらかの空間の属性の数（`*UDF FreeEASpace`を含む）が`ExtendedAttributeParser`の`max_attributes`を超える（`kTooBig`） |
| `find_xattr_value` | `public` | `space`: 1 つの Extended Attributes Space。`name`: 名前 | 名前が`name`の`*rurifs Linux XATTR`の値。無ければ値なし（識別鍵を探すのに使う） | 空間を解けない、値の長さが属性に収まらなければ`kUnsupportedFormat` |
| `new_xattr_spaces` | `public` | `entries`: xattr の名前と値。`embedded_room`: `with_xattr`と同じ | 空の空間から、`entries`の`*rurifs Linux XATTR`を順に`place_added`した 2 つの空間。合計と属性の数の上限は確かめない（呼び出し側が値の大きさを決めている。`NamespaceEditor`の ACL の継承） | 失敗しない |
| `place_added` | `-`（匿名名前空間） | `in_embedded`/`in_icb`: 並べた列。`attribute`: 足す属性。`embedded_room`: 同上 | なし（`void`）。embedded 側に足して`arranged()`した大きさが`embedded_room`以下ならそこへ、超えれば icb 側に足す | 失敗しない |
| `exceeds_attribute_count` | `-`（匿名名前空間） | `in_embedded`/`in_icb`: 並べた列 | どちらかの要素数が`ExtendedAttributeParser::Limits`の`max_attributes`の既定値を超えるか | 失敗しない |
| `stamp_attribute_header` | `public` | `space`: 空間。`location`: 記録する位置の論理ブロック番号 | なし（`void`）。先頭が Extended Attribute Header Descriptor なら、Tag Location を`location`にして Tag を入れ直す。そうでなければ何もしない | 失敗しない |
| `attribute_icb_entry` | `public` | `entry_block`: Extended File Entry を置く論理ブロック番号。`pieces`: 内容の断片。`recorded`: 日時 | Extended Attribute ICB の Extended File Entry（File Type 8、Strategy Type 4、断片ごとの`long_ad`、Information Length・Object Size は断片の長さの和、4 つの日時は`recorded`、rurifs の Implementation Identifier）（`DescriptorWriter::write_attribute_icb()`） | 失敗しない |
| `slices_of` | `-`（匿名名前空間） | `space`: 空間 | 先頭の Extended Attribute Header Descriptor を除いた属性の列（`Slice`） | 共通部より短い、長さが 12 未満・4 の倍数でない・空間を超える（`kUnsupportedFormat`） |
| `has_identifier` | `-`（匿名名前空間） | `slice`: 属性。`identifier`: 識別子 | Implementation Use の属性で、Implementation Identifier の 23 バイトが`identifier`を 0 で埋めたものと同じか | 失敗しない |
| `is_rurifs_named` | `-`（匿名名前空間） | `slice`: 属性。`name`: 名前 | 名前が`name`の`*rurifs Linux XATTR`か | 失敗しない |
| `group_of` | `-`（匿名名前空間） | `slice`: 属性 | 並べる群。Attribute Type が 2048 未満は 0、論理ブロックより短い Implementation Use は 1、論理ブロック以上の Implementation Use は 2、Application Use は 3 | 失敗しない |
| `arranged` | `-`（匿名名前空間） | `slices`: 属性の列 | 並べた列。`*UDF FreeEASpace`を除き、群の順に（群の中は今の順）並べ、群 2 の属性は`extend_to_block()`し、その前に`pad_to_block()`で隙間を入れる | 失敗しない |
| `extend_to_block` | `-`（匿名名前空間） | `slice`: 群 2 の属性 | なし（`void`）。`*rurifs Linux XATTR`なら長さを論理ブロックの倍数へゼロで伸ばし、Attribute Length とヘッダチェックサムを入れ直す。ほかの実装の属性は変えない | 失敗しない |
| `pad_to_block` | `-`（匿名名前空間） | `placed`: 並べた列。`offset`: 空間の中の今の位置 | なし（`void`）。位置が論理ブロックの境界でなければ、境界までの`*UDF FreeEASpace`を積む。隙間が`kMinFreeSpaceBytes`より小さければ、1024 バイトと「隙間 + 1024 バイト」の 2 つに分けて積む（どちらも論理ブロックより短くし、ブロック境界から始めなくてよい属性にする） | 失敗しない |
| `free_space_attribute` | `-`（匿名名前空間） | `length`: 長さ | `*UDF FreeEASpace`の Implementation Use Extended Attribute（識別子の接尾辞は UDF Revision 2.50） | 失敗しない |
| `assemble` | `-`（匿名名前空間） | `slices`: 並べた列 | 空間のバイト列。先頭に Extended Attribute Header Descriptor（Tag Location 0）を置く。Implementation Attributes Location と Application Attributes Location は群 1・2 と群 3 の最初の位置で、その群が無ければ #FFFFFFFF。列が空なら空 | 失敗しない |
| `assembled_size` | `-`（匿名名前空間） | `slices`: 並べた列 | `assemble()`の大きさ | 失敗しない |
| `header_of` | `-`（匿名名前空間） | 2 つの位置 | Extended Attribute Header Descriptor（24 バイト） | 失敗しない |
| `use_area_checksum` | `-`（匿名名前空間） | `attribute`: 属性 | 先頭 48 バイトの和の下位 16 ビット | 失敗しない |
| `append_long_ad` | `-`（匿名名前空間） | `out`: 積み先。`piece`: 内容の断片 | なし（`void`）。断片の長さと位置の`long_ad`を積む | 失敗しない |
| `implementation_identifier` | `-`（匿名名前空間） | なし | rurifs の Implementation Identifier | 失敗しない |
| `too_big` | `-`（匿名名前空間） | なし | 上限を超えたことを表す`kTooBig`の`Error` | 失敗しない |

**依存関係**: `DescriptorWriter` / `crc_ccitt` / `compute_tag_checksum` / `ExtendedAttributeParser`（Attribute Type の定数と`Limits`の既定値）

**設計上の要点**:
- **ほかの実装が書いた属性はバイト列のまま残す**。UDF は、見つけた Extended Attribute を保存することを実装に求めている
- **論理ブロック以上の属性はブロック境界から始めて境界で終わらせ、空間を「Attribute Type が 2048 未満・ブロックに揃えない Implementation Use・ブロックに揃える Implementation Use・Application Use」の順にする**。UDF の決まりである。隙間は`*UDF FreeEASpace`で示す。`*UDF FreeEASpace`は組み直すたびに作り直す
- **読み出し側が読み切れない空間を作らない**。属性の数の上限は読み出し側（`ExtendedAttributeParser`）の上限と同じ値を使い、超える空間を作る`setxattr`は`E2BIG`にする。超えると、成功と返した値が読めなくなる
- **embedded 側に入らない属性は icb 側に入れる**。どちらに入れるかは呼び出し側が渡す`embedded_room`で決める（File Entry の空きは、ノードの内容によって違うため）
- **Header の Tag Location は記録する位置が決まるまで 0 にしておく**。読み出す側の実装には、Tag Location を File Entry の位置と比べるものがある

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

[[nodiscard]] Result<std::vector<std::byte>> encode_pathname(std::string_view path);

inline constexpr std::size_t kMaxEmbeddedPathBytes = 1832;
```

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `crc_ccitt` | `data`: CRC対象のバイト列（descriptor 本体。タグ16バイトは含まない） | 計算したCRC値 | 失敗しない |
| `make_table`（匿名名前空間） | なし | 256 エントリの索引表。`consteval`のため実行時には呼べない | 失敗しない |
| `table_entry`（匿名名前空間） | `index`: 索引 | 索引表の`index`番目の値 | 失敗しない |
| `decode_pathname` | `raw`: Path Componentの列 | 復元したPOSIXのパス文字列 | Component Type 1と未知の型は`kUnsupportedPathComponent`、Component Identifierが残りのバイト数に収まらなければ`kTruncatedDescriptor` |
| `read_component_header` | `reader`: Path Component の先頭を指す読み出し位置 | Component Type・Length of Component Identifier・Component File Version Number（`PathComponentHeader`）。読んだ 4 バイトだけ進める | 4 バイトに満たなければ`kTruncatedDescriptor`。`decode_pathname`はこの失敗を列の終わりとして扱う |
| `encode_pathname` | `path`: POSIX のパス文字列 | Path Component の列。`/`で始まれば Component Type 2、`.`は 4、`..`は 3、ほかは 5 と`encode_cs0()`の名前（Component File Version Number は 0）。空の要素（続く`/`・末尾の`/`）は書かない。`decode_pathname()`で戻すと、`/`の連続を 1 つにしたパスになる | パスが空（`kInvalidOption`）、要素を CS0 にできない（`encode_cs0()`の`Error`）、要素の CS0 が 255 バイトを超える（`kNameTooLong`） |
| `encode_component`（匿名名前空間） | `name`: 要素 1 つ。`out`: 積み先 | なし（`Result<void>`）。空なら書かない、`.`は Component Type 4、`..`は 3、ほかは 5 と`encode_cs0()`の名前を`put_component`で積む | CS0 にできない（`encode_cs0()`の`Error`）、CS0 が 255 バイトを超える（`kNameTooLong`） |
| `put_component`（匿名名前空間） | `out`: 積み先。`type`: Component Type。`identifier`: Component Identifier | なし（`void`）。Component Type・Length of Component Identifier・Component File Version Number（0）と識別子を積む | 失敗しない |
| `invalid_path`（匿名名前空間） | `code`/`detail`: 種類と説明 | `Error` | 失敗しない |
| `kMaxComponentBytes`（匿名名前空間） | - | 要素の CS0 の最大のバイト数（255） | - |
| `kMaxEmbeddedPathBytes` | - | シンボリックリンクの Path Component の列を embedded data で記録できる最大のバイト数（1832 = 2048 − Extended File Entry の 216。Extended Attribute を持たないとき） | - |
| `append_component`（匿名名前空間） | `path`: 組み立て中のパス。`name`: 継ぎ足す要素 | なし（`void`）。`path`が空でも`/`で終わってもいなければ`/`を補ってから`name`を継ぎ足す（Component Type 2 の直後に`//`が並ばないようにする） | 失敗しない |

**依存関係**: `decode_pathname`は`OstaCompressedUnicode::decode_cs0`(要素名の復号)と`ByteReader`に、`encode_pathname`は`OstaCompressedUnicode::encode_cs0`に依存する

**設計上の要点**:
- `crc_ccitt` を非メンバ関数にするのは、`DescriptorFactory` の状態に依存せず、
  既知ベクタと 1 対 1 で照合できるようにするためである
- 索引表を`consteval`の`make_table`で作るのは、表の生成コードを実行ファイルに残さず、
  構造カバレッジの対象から外すためである
