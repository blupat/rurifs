#include "rurifs/fs/journal_format.hpp"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

#include "rurifs/common/checksum.hpp"
#include "rurifs/fs/inode_allocator.hpp"

namespace rurifs {
namespace {

constexpr std::array<char, 8> kSegmentMagic{'R', 'U', 'R', 'I', 'J', 'R', 'N', 'L'};
constexpr std::uint16_t kFormatVersion = 1;
constexpr std::uint32_t kRecordMagic = 0x4345524AU;  // ASCII "JREC"
constexpr std::size_t kSegmentCrcOffset = 60;
constexpr std::size_t kRecordCrcOffset = 24;
constexpr std::size_t kRecordAlignment = 8;

constexpr std::uint16_t kKindData = 1;
constexpr std::uint16_t kKindNamespace = 2;
constexpr std::uint16_t kKindAttributes = 3;
constexpr std::uint16_t kKindAllocate = 4;
constexpr std::uint16_t kKindNode = 5;
constexpr std::uint16_t kKindBegin = 6;
constexpr std::uint16_t kKindStop = 7;
constexpr std::uint16_t kKindRecorded = 8;
constexpr std::uint16_t kKindState = 16;
constexpr std::uint16_t kKindAppend = 17;
constexpr std::uint16_t kKindOverwrite = 18;
constexpr std::uint16_t kKindCandidates = 19;
// 範囲の無い候補の欄の大きさ（範囲の数 2 つ）
constexpr std::size_t kMinCandidateBytes = 8;

constexpr std::uint8_t kChangedSize = 1U << 0U;
constexpr std::uint8_t kChangedMode = 1U << 1U;
constexpr std::uint8_t kChangedUid = 1U << 2U;
constexpr std::uint8_t kChangedGid = 1U << 3U;
constexpr std::uint8_t kChangedAccess = 1U << 4U;
constexpr std::uint8_t kChangedModify = 1U << 5U;

// リトルエンディアンで積む
class FieldWriter {
 public:
  void u8(std::uint8_t value) { bytes_.push_back(static_cast<std::byte>(value)); }
  void u16(std::uint16_t value) { put(value, 2); }
  void u32(std::uint32_t value) { put(value, 4); }
  void u64(std::uint64_t value) { put(value, 8); }
  void i64(std::int64_t value) { put(static_cast<std::uint64_t>(value), 8); }
  void raw(std::span<const std::byte> data) {
    bytes_.insert(bytes_.end(), data.begin(), data.end());
  }
  void bytes(std::span<const std::byte> data) {
    u32(static_cast<std::uint32_t>(data.size()));
    raw(data);
  }
  void text(std::string_view value) {
    u32(static_cast<std::uint32_t>(value.size()));
    for (const char character : value) {
      bytes_.push_back(static_cast<std::byte>(character));
    }
  }
  void time(FileTime value) { i64(value.time_since_epoch().count()); }
  void times(const Timestamps& value) {
    time(value.access);
    time(value.modify);
    time(value.attribute);
    time(value.create.value_or(FileTime{}));
    std::uint8_t flags = 0;
    flags |= value.access_invalid ? 1U : 0U;
    flags |= value.modify_invalid ? 2U : 0U;
    flags |= value.attribute_invalid ? 4U : 0U;
    flags |= value.create_invalid ? 8U : 0U;
    flags |= value.create.has_value() ? 16U : 0U;
    u8(flags);
  }
  void borrow(std::span<const std::byte> data) {
    parts_.push_back(RecordPart{.fields = std::exchange(bytes_, {}), .borrowed = data});
  }
  [[nodiscard]] std::vector<std::byte> take() { return std::move(bytes_); }
  [[nodiscard]] std::vector<RecordPart> take_parts() {
    borrow({});
    return std::move(parts_);
  }

 private:
  void put(std::uint64_t value, std::size_t width) {
    for (std::size_t index = 0; index < width; ++index) {
      bytes_.push_back(static_cast<std::byte>((value >> (8U * index)) & 0xFFU));
    }
  }

  std::vector<std::byte> bytes_;
  std::vector<RecordPart> parts_;
};

// 境界を確かめながら読む。足りなくなったら以後は 0 を返し、ok() が偽になる
class FieldReader {
 public:
  explicit FieldReader(std::span<const std::byte> data) noexcept : data_(data) {}

  std::uint8_t u8() { return static_cast<std::uint8_t>(get(1)); }
  std::uint16_t u16() { return static_cast<std::uint16_t>(get(2)); }
  std::uint32_t u32() { return static_cast<std::uint32_t>(get(4)); }
  std::uint64_t u64() { return get(8); }
  std::int64_t i64() { return static_cast<std::int64_t>(get(8)); }
  std::span<const std::byte> raw(std::size_t size) {
    if (!take(size)) {
      return {};
    }
    return data_.subspan(offset_ - size, size);
  }
  std::vector<std::byte> bytes() {
    const std::span<const std::byte> data = raw(u32());
    return {data.begin(), data.end()};
  }
  std::string text() {
    const std::span<const std::byte> data = raw(u32());
    std::string value;
    value.reserve(data.size());
    for (const std::byte character : data) {
      value.push_back(static_cast<char>(character));
    }
    return value;
  }
  FileTime time() { return FileTime{std::chrono::microseconds{i64()}}; }
  Timestamps times() {
    Timestamps value;
    value.access = time();
    value.modify = time();
    value.attribute = time();
    const FileTime create = time();
    const std::uint8_t flags = u8();
    value.access_invalid = (flags & 1U) != 0;
    value.modify_invalid = (flags & 2U) != 0;
    value.attribute_invalid = (flags & 4U) != 0;
    value.create_invalid = (flags & 8U) != 0;
    if ((flags & 16U) != 0) {
      value.create = create;
    }
    return value;
  }
  [[nodiscard]] bool ok() const noexcept { return ok_; }
  [[nodiscard]] std::size_t remaining() const noexcept { return data_.size() - offset_; }

 private:
  bool take(std::size_t size) {
    if (!ok_ || size > data_.size() - offset_) {
      ok_ = false;
      return false;
    }
    offset_ += size;
    return true;
  }
  std::uint64_t get(std::size_t width) {
    if (!take(width)) {
      return 0;
    }
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < width; ++index) {
      value |= std::to_integer<std::uint64_t>(data_[offset_ - width + index]) << (8U * index);
    }
    return value;
  }

  std::span<const std::byte> data_;
  std::size_t offset_ = 0;
  bool ok_ = true;
};

void write_ranges(FieldWriter& writer, const std::vector<BlockRange>& ranges) {
  writer.u32(static_cast<std::uint32_t>(ranges.size()));
  for (const BlockRange& range : ranges) {
    writer.u32(range.first_block);
    writer.u32(range.block_count);
  }
}

std::vector<BlockRange> read_ranges(FieldReader& reader) {
  std::vector<BlockRange> ranges;
  const std::uint32_t count = reader.u32();
  for (std::uint32_t index = 0; index < count && reader.ok(); ++index) {
    BlockRange range;
    range.first_block = reader.u32();
    range.block_count = reader.u32();
    ranges.push_back(range);
  }
  return ranges;
}

void write_candidates(FieldWriter& writer, const BlockCandidates& candidates) {
  write_ranges(writer, candidates.physical);
  write_ranges(writer, candidates.metadata);
}

BlockCandidates read_candidates(FieldReader& reader) {
  BlockCandidates candidates;
  candidates.physical = read_ranges(reader);
  candidates.metadata = read_ranges(reader);
  return candidates;
}

std::uint32_t le32_of(std::span<const std::byte> data, std::size_t offset) {
  FieldReader reader(data.subspan(offset, 4));
  return reader.u32();
}

void put_le32(std::span<std::byte> data, std::size_t offset, std::uint32_t value) {
  for (std::size_t index = 0; index < 4; ++index) {
    data[offset + index] = static_cast<std::byte>((value >> (8U * index)) & 0xFFU);
  }
}

void write_node(FieldWriter& writer, const NodeValue& node) {
  writer.u64(node.ino);
  writer.u8(static_cast<std::uint8_t>(node.kind));
  writer.u64(node.unique_id);
  writer.u32(node.mode);
  writer.u32(node.uid);
  writer.u32(node.gid);
  writer.u32(node.link_count);
  writer.u64(node.size);
  writer.times(node.times);
  writer.text(node.symlink_target);
  writer.bytes(node.spaces.embedded);
  writer.bytes(node.spaces.icb);
}

NodeValue read_node(FieldReader& reader) {
  NodeValue node;
  node.ino = reader.u64();
  node.kind = static_cast<FileKind>(reader.u8());
  node.unique_id = reader.u64();
  node.mode = reader.u32();
  node.uid = reader.u32();
  node.gid = reader.u32();
  node.link_count = reader.u32();
  node.size = reader.u64();
  node.times = reader.times();
  node.symlink_target = reader.text();
  node.spaces.embedded = reader.bytes();
  node.spaces.icb = reader.bytes();
  return node;
}

void write_images(FieldWriter& writer, std::span<const EccImage> images) {
  writer.u32(static_cast<std::uint32_t>(images.size()));
  for (const EccImage& image : images) {
    writer.u64(image.lba);
    writer.borrow(image.bytes);
  }
}

// レコードの中身を書く（ChangeRecord と DiscRecord の各型）
class PayloadWriter {
 public:
  explicit PayloadWriter(FieldWriter& writer) noexcept : writer_(writer) {}

  std::uint16_t operator()(const DataRecord& record) const {
    writer_.u64(record.ino);
    writer_.u64(record.offset);
    writer_.u32(static_cast<std::uint32_t>(record.bytes.size()));
    writer_.borrow(record.bytes);
    return kKindData;
  }
  std::uint16_t operator()(const NamespaceRecord& record) const {
    writer_.u32(static_cast<std::uint32_t>(record.entries.size()));
    for (const EntryValue& value : record.entries) {
      writer_.u64(value.directory);
      writer_.text(value.name);
      // 名前を除いたときは、指す inode 番号・種類・Unique ID・隠しかを 0 にする
      const DirEntry entry = value.entry.value_or(
          DirEntry{.name = {}, .ino = 0, .kind = FileKind{}, .hidden = false, .unique_id = 0});
      writer_.u8(value.entry.has_value() ? 1U : 0U);
      writer_.u64(entry.ino);
      writer_.u8(static_cast<std::uint8_t>(entry.kind));
      writer_.u32(entry.unique_id);
      writer_.u8(entry.hidden ? 1U : 0U);
    }
    writer_.u32(static_cast<std::uint32_t>(record.nodes.size()));
    for (const NodeValue& node : record.nodes) {
      write_node(writer_, node);
    }
    writer_.u32(static_cast<std::uint32_t>(record.removed.size()));
    for (const Ino ino : record.removed) {
      writer_.u64(ino);
    }
    return kKindNamespace;
  }
  std::uint16_t operator()(const AttributeRecord& record) const {
    const AttrChange& change = record.change;
    std::uint8_t changed = 0;
    changed |= change.size.has_value() ? kChangedSize : 0U;
    changed |= change.mode.has_value() ? kChangedMode : 0U;
    changed |= change.uid.has_value() ? kChangedUid : 0U;
    changed |= change.gid.has_value() ? kChangedGid : 0U;
    changed |= change.access.has_value() ? kChangedAccess : 0U;
    changed |= change.modify.has_value() ? kChangedModify : 0U;
    writer_.u64(record.ino);
    writer_.u8(changed);
    writer_.u64(change.size.value_or(0));
    writer_.u32(change.mode.value_or(0));
    writer_.u32(change.uid.value_or(0));
    writer_.u32(change.gid.value_or(0));
    writer_.time(change.access.value_or(FileTime{}));
    writer_.time(change.modify.value_or(FileTime{}));
    return kKindAttributes;
  }
  std::uint16_t operator()(const AllocateRecord& record) const {
    writer_.u64(record.ino);
    writer_.u8(static_cast<std::uint8_t>(record.mode));
    writer_.u64(record.offset);
    writer_.u64(record.length);
    return kKindAllocate;
  }
  std::uint16_t operator()(const NodeRecord& record) const {
    write_node(writer_, record.node);
    return kKindNode;
  }
  std::uint16_t operator()(const BeginMarker& record) const {
    writer_.u8(record.is_resumed ? 1U : 0U);
    return kKindBegin;
  }
  std::uint16_t operator()(const StopMarker& record) const {
    writer_.u8(static_cast<std::uint8_t>(record.reason));
    return kKindStop;
  }
  std::uint16_t operator()(const RecordedMarker& record) const {
    writer_.u64(record.through);
    writer_.u32(static_cast<std::uint32_t>(record.unrecorded.size()));
    for (const UnrecordedFrom& from : record.unrecorded) {
      writer_.u64(from.ino);
      writer_.u64(from.first);
    }
    return kKindRecorded;
  }
  std::uint16_t operator()(const StateRecord& record) const {
    writer_.u32(static_cast<std::uint32_t>(record.blocks.size()));
    for (const WatchedBlock& block : record.blocks) {
      writer_.u64(block.lba);
      writer_.u64(block.crc);
    }
    writer_.u8(record.recorded_blocks.has_value() ? 1U : 0U);
    writer_.u64(record.recorded_blocks.value_or(0));
    writer_.u8(record.is_applicable ? 1U : 0U);
    write_candidates(writer_, record.candidates);
    return kKindState;
  }
  std::uint16_t operator()(const AppendNotice& record) const {
    writer_.u64(record.first);
    writer_.u32(record.blocks);
    return kKindAppend;
  }
  std::uint16_t operator()(const OverwriteRecord& record) const {
    std::vector<EccImage> images;
    images.reserve(record.images.size());
    for (const OverwriteImage& image : record.images) {
      images.push_back(EccImage{.lba = image.lba, .bytes = image.bytes});
    }
    write_images(writer_, images);
    return kKindOverwrite;
  }
  std::uint16_t operator()(const CandidateRecord& record) const {
    write_candidates(writer_, record.added);
    return kKindCandidates;
  }

 private:
  FieldWriter& writer_;
};

FieldWriter begin_record() {
  FieldWriter writer;
  writer.raw(std::array<std::byte, kRecordHeaderBytes>{});
  return writer;
}

EncodedRecord finish_record(FieldWriter& writer, std::uint64_t sequence, std::uint16_t kind) {
  std::vector<RecordPart> parts = writer.take_parts();
  std::size_t bytes = 0;
  for (const RecordPart& part : parts) {
    bytes += part.fields.size() + part.borrowed.size();
  }
  const std::size_t length = ((bytes + kRecordAlignment - 1) / kRecordAlignment) * kRecordAlignment;
  std::vector<std::byte>& last = parts.back().fields;
  last.resize(last.size() + (length - bytes));
  FieldWriter header;
  header.u32(kRecordMagic);
  header.u16(kind);
  header.u16(0);
  header.u32(static_cast<std::uint32_t>(length));
  header.u32(0);
  header.u64(sequence);
  header.u32(0);
  header.u32(0);
  std::vector<std::byte>& first = parts.front().fields;
  std::ranges::copy(header.take(), first.begin());
  Crc32c crc;
  for (const RecordPart& part : parts) {
    crc.add(part.fields);
    crc.add(part.borrowed);
  }
  put_le32(first, kRecordCrcOffset, crc.value());
  return EncodedRecord(std::move(parts));
}

template <typename Record>
EncodedRecord encode_record(std::uint64_t sequence, const Record& record) {
  FieldWriter writer = begin_record();
  const std::uint16_t kind = std::visit(PayloadWriter{writer}, record);
  return finish_record(writer, sequence, kind);
}

NamespaceRecord read_namespace(FieldReader& reader) {
  NamespaceRecord record;
  const std::uint32_t entries = reader.u32();
  for (std::uint32_t index = 0; index < entries && reader.ok(); ++index) {
    EntryValue value;
    value.directory = reader.u64();
    value.name = reader.text();
    const bool is_present = reader.u8() != 0;
    DirEntry entry;
    entry.name = value.name;
    entry.ino = reader.u64();
    entry.kind = static_cast<FileKind>(reader.u8());
    entry.unique_id = reader.u32();
    entry.hidden = reader.u8() != 0;
    if (is_present) {
      value.entry = std::move(entry);
    }
    record.entries.push_back(std::move(value));
  }
  const std::uint32_t nodes = reader.u32();
  for (std::uint32_t index = 0; index < nodes && reader.ok(); ++index) {
    record.nodes.push_back(read_node(reader));
  }
  const std::uint32_t removed = reader.u32();
  for (std::uint32_t index = 0; index < removed && reader.ok(); ++index) {
    record.removed.push_back(reader.u64());
  }
  return record;
}

// 変えた属性のビットが立っていれば、その値を入れる
template <typename Value>
std::optional<Value> changed_value(std::uint8_t changed, std::uint8_t bit, Value value) {
  if ((changed & bit) == 0) {
    return std::nullopt;
  }
  return value;
}

RecordedMarker read_recorded(FieldReader& reader) {
  RecordedMarker record;
  record.through = reader.u64();
  const std::uint32_t count = reader.u32();
  for (std::uint32_t index = 0; index < count && reader.ok(); ++index) {
    UnrecordedFrom from;
    from.ino = reader.u64();
    from.first = reader.u64();
    record.unrecorded.push_back(from);
  }
  return record;
}

AttributeRecord read_attributes(FieldReader& reader) {
  AttributeRecord record;
  record.ino = reader.u64();
  const std::uint8_t changed = reader.u8();
  record.change.size = changed_value(changed, kChangedSize, reader.u64());
  record.change.mode = changed_value(changed, kChangedMode, reader.u32());
  record.change.uid = changed_value(changed, kChangedUid, reader.u32());
  record.change.gid = changed_value(changed, kChangedGid, reader.u32());
  record.change.access = changed_value(changed, kChangedAccess, reader.time());
  record.change.modify = changed_value(changed, kChangedModify, reader.time());
  return record;
}

std::optional<ChangeRecord> read_change(std::uint16_t kind, FieldReader& reader) {
  switch (kind) {
    case kKindData: {
      DataRecord record;
      record.ino = reader.u64();
      record.offset = reader.u64();
      record.bytes = reader.bytes();
      return ChangeRecord{std::move(record)};
    }
    case kKindNamespace:
      return ChangeRecord{read_namespace(reader)};
    case kKindAttributes:
      return ChangeRecord{read_attributes(reader)};
    case kKindAllocate: {
      AllocateRecord record;
      record.ino = reader.u64();
      record.mode = static_cast<FallocateMode>(reader.u8());
      record.offset = reader.u64();
      record.length = reader.u64();
      return ChangeRecord{record};
    }
    case kKindNode:
      return ChangeRecord{NodeRecord{.node = read_node(reader)}};
    case kKindBegin:
      return ChangeRecord{BeginMarker{.is_resumed = reader.u8() != 0}};
    case kKindStop:
      return ChangeRecord{StopMarker{.reason = static_cast<StopReason>(reader.u8())}};
    case kKindRecorded:
      return ChangeRecord{read_recorded(reader)};
    default:
      return std::nullopt;
  }
}

std::optional<DiscRecord> read_disc(std::uint16_t kind, FieldReader& reader) {
  switch (kind) {
    case kKindState: {
      StateRecord record;
      const std::uint32_t blocks = reader.u32();
      for (std::uint32_t index = 0; index < blocks && reader.ok(); ++index) {
        WatchedBlock block;
        block.lba = reader.u64();
        block.crc = reader.u64();
        record.blocks.push_back(block);
      }
      const bool has_recorded = reader.u8() != 0;
      const std::uint64_t recorded = reader.u64();
      if (has_recorded) {
        record.recorded_blocks = recorded;
      }
      record.is_applicable = reader.u8() != 0;
      // 以前の版が書いたレコードには候補の欄が無く、残りは 8 の倍数への埋めだけになる
      if (reader.remaining() >= kMinCandidateBytes) {
        record.candidates = read_candidates(reader);
      }
      return DiscRecord{std::move(record)};
    }
    case kKindAppend: {
      AppendNotice record;
      record.first = reader.u64();
      record.blocks = reader.u32();
      return DiscRecord{record};
    }
    case kKindOverwrite: {
      OverwriteRecord record;
      const std::uint32_t images = reader.u32();
      for (std::uint32_t index = 0; index < images && reader.ok(); ++index) {
        OverwriteImage image;
        image.lba = reader.u64();
        const std::span<const std::byte> bytes = reader.raw(kEccBlockSize);
        image.bytes.assign(bytes.begin(), bytes.end());
        record.images.push_back(std::move(image));
      }
      return DiscRecord{std::move(record)};
    }
    case kKindCandidates:
      return DiscRecord{CandidateRecord{.added = read_candidates(reader)}};
    default:
      return std::nullopt;
  }
}

std::uint32_t record_crc_of(std::span<const std::byte> record) {
  constexpr std::array<std::byte, sizeof(std::uint32_t)> kEmptyCrc{};
  Crc32c crc;
  crc.add(record.first(kRecordCrcOffset));
  crc.add(kEmptyCrc);
  crc.add(record.subspan(kRecordCrcOffset + kEmptyCrc.size()));
  return crc.value();
}

// 先頭の後ろのレコードを、読むのをやめるまで読む
template <typename Record, typename ReadFunction>
std::vector<Sequenced<Record>> decode_records(std::span<const std::byte> segment,
                                              ReadFunction read_record) {
  std::vector<Sequenced<Record>> records;
  std::size_t offset = kSegmentHeaderBytes;
  while (segment.size() - offset >= kRecordHeaderBytes) {
    const std::span<const std::byte> rest = segment.subspan(offset);
    FieldReader header(rest.first(kRecordHeaderBytes));
    const std::uint32_t magic = header.u32();
    const std::uint16_t kind = header.u16();
    static_cast<void>(header.u16());
    const std::uint32_t length = header.u32();
    static_cast<void>(header.u32());
    const std::uint64_t sequence = header.u64();
    const bool is_framed = magic == kRecordMagic && length >= kRecordHeaderBytes &&
                           length % kRecordAlignment == 0 && length <= rest.size();
    if (!is_framed) {
      break;
    }
    if (record_crc_of(rest.first(length)) != le32_of(rest, kRecordCrcOffset)) {
      break;
    }
    FieldReader body(rest.subspan(kRecordHeaderBytes, length - kRecordHeaderBytes));
    std::optional<Record> record = read_record(kind, body);
    if (!record.has_value() || !body.ok()) {
      break;
    }
    records.push_back(Sequenced<Record>{.sequence = sequence, .record = std::move(*record)});
    offset += length;
  }
  return records;
}

Error unsupported(std::string detail) {
  return Error{.code = ErrorCode::kUnsupportedFormat,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::move(detail)};
}

template <typename Encoded>
concept PiecesOnRvalue = requires(Encoded& encoded) { std::move(encoded).pieces(); };
template <typename Encoded>
concept PiecesOnLvalue = requires(Encoded& encoded) { encoded.pieces(); };
static_assert(!PiecesOnRvalue<EncodedRecord>, "一時オブジェクトの部分は取り出せない");
static_assert(PiecesOnLvalue<EncodedRecord>, "名前のある変数の部分は取り出せる");

template <typename Record>
concept EncodableChange =
    requires(Record&& record) { encode_change(1, std::forward<Record>(record)); };
template <typename Record>
concept EncodableDisc = requires(Record&& record) { encode_disc(1, std::forward<Record>(record)); };
static_assert(!EncodableChange<ChangeRecord>, "一時オブジェクトのレコードを指せない");
static_assert(!EncodableChange<DataRecord&>, "変換でできる一時オブジェクトも指せない");
static_assert(EncodableChange<const ChangeRecord&>, "名前のあるレコードは指せる");
static_assert(!EncodableDisc<DiscRecord>, "一時オブジェクトのレコードを指せない");
static_assert(!EncodableDisc<OverwriteRecord&>, "変換でできる一時オブジェクトも指せない");
static_assert(EncodableDisc<const DiscRecord&>, "名前のあるレコードは指せる");

}  // namespace

EncodedRecord::EncodedRecord(std::vector<RecordPart> parts) noexcept : parts_(std::move(parts)) {}

std::vector<std::span<const std::byte>> EncodedRecord::pieces() const& {
  std::vector<std::span<const std::byte>> pieces;
  pieces.reserve(parts_.size() * 2);
  for (const RecordPart& part : parts_) {
    for (const std::span<const std::byte> piece : {std::span{part.fields}, part.borrowed}) {
      if (!piece.empty()) {
        pieces.push_back(piece);
      }
    }
  }
  return pieces;
}

NodeValue node_value_of(const Node& node) {
  const InodeAttr& attr = node.attr();
  NodeValue value;
  value.ino = attr.ino;
  value.kind = attr.kind;
  value.unique_id = InodeAllocator::unique_id_of(attr.ino);
  value.mode = attr.mode;
  value.uid = attr.uid;
  value.gid = attr.gid;
  value.link_count = attr.link_count;
  value.size = attr.size;
  value.times = attr.times;
  if (const auto* target = std::get_if<SymlinkTarget>(&node.content())) {
    value.symlink_target = *target;
  }
  if (node.xattr_spaces() != nullptr) {
    value.spaces = *node.xattr_spaces();
  }
  return value;
}

std::vector<std::byte> encode_segment_header(const SegmentHeader& header) {
  FieldWriter writer;
  writer.raw(std::as_bytes(std::span{kSegmentMagic}));
  writer.u16(kFormatVersion);
  writer.u8(static_cast<std::uint8_t>(header.log));
  writer.u8(0);
  writer.u32(header.number);
  writer.raw(header.key);
  writer.u64(header.first_sequence);
  std::vector<std::byte> bytes = writer.take();
  bytes.resize(kSegmentHeaderBytes);
  put_le32(bytes, kSegmentCrcOffset, crc32c(std::span{bytes}.first(kSegmentCrcOffset)));
  return bytes;
}

Result<SegmentHeader> decode_segment_header(std::span<const std::byte> bytes, JournalLog log,
                                            const JournalKey& key) {
  if (bytes.size() < kSegmentHeaderBytes) {
    return unsupported("the journal segment is shorter than its header");
  }
  FieldReader reader(bytes.first(kSegmentHeaderBytes));
  const std::span<const std::byte> magic = reader.raw(kSegmentMagic.size());
  const std::uint16_t version = reader.u16();
  const std::uint8_t kind = reader.u8();
  static_cast<void>(reader.u8());
  SegmentHeader header;
  header.log = log;
  header.number = reader.u32();
  std::ranges::copy(reader.raw(kJournalKeyBytes), header.key.begin());
  header.first_sequence = reader.u64();
  const std::uint32_t crc = le32_of(bytes, kSegmentCrcOffset);
  const bool is_valid = std::ranges::equal(magic, std::as_bytes(std::span{kSegmentMagic})) &&
                        version == kFormatVersion && kind == static_cast<std::uint8_t>(log) &&
                        header.key == key && crc == crc32c(bytes.first(kSegmentCrcOffset));
  if (!is_valid) {
    return unsupported("the journal segment header does not match");
  }
  return header;
}

EncodedRecord encode_change(std::uint64_t sequence, const ChangeRecord& record) {
  return encode_record(sequence, record);
}

EncodedRecord encode_disc(std::uint64_t sequence, const DiscRecord& record) {
  return encode_record(sequence, record);
}

EncodedRecord encode_overwrite(std::uint64_t sequence, std::span<const EccImage> images) {
  FieldWriter writer = begin_record();
  write_images(writer, images);
  return finish_record(writer, sequence, kKindOverwrite);
}

Result<std::vector<Sequenced<ChangeRecord>>> decode_changes(std::span<const std::byte> segment,
                                                            const JournalKey& key) {
  const Result<SegmentHeader> header = decode_segment_header(segment, JournalLog::kChanges, key);
  const Error* invalid = header.error_if_failed();
  if (invalid != nullptr) {
    return *invalid;
  }
  return decode_records<ChangeRecord>(segment, read_change);
}

Result<std::vector<Sequenced<DiscRecord>>> decode_discs(std::span<const std::byte> segment,
                                                        const JournalKey& key) {
  const Result<SegmentHeader> header = decode_segment_header(segment, JournalLog::kDisc, key);
  const Error* invalid = header.error_if_failed();
  if (invalid != nullptr) {
    return *invalid;
  }
  return decode_records<DiscRecord>(segment, read_disc);
}

}  // namespace rurifs
