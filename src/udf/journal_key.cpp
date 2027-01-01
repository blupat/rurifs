#include "rurifs/udf/journal_key.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/xattr_space.hpp"

namespace rurifs {
namespace {

constexpr std::string_view kJournalKeyName = "journal-key";
constexpr std::byte kJournalKeyVersion{1};
constexpr std::size_t kJournalKeyValueBytes = 1 + kJournalKeyBytes;
// Extended File Entry の 1 ブロックのうち、見出しを除いた Extended Attributes 欄に使える大きさ
constexpr std::size_t kEmbeddedRoom = kLogicalBlockSize - kExtendedFileEntryHeadBytes;

std::vector<std::byte> value_of(const JournalKey& key) {
  std::vector<std::byte> value{kJournalKeyVersion};
  value.insert(value.end(), key.begin(), key.end());
  return value;
}

Error unsupported(std::string detail) {
  return Error{.code = ErrorCode::kUnsupportedFormat,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::move(detail)};
}

}  // namespace

Result<JournalKey> make_journal_key(FileCalls& calls) {
  JournalKey key{};
  const long filled = calls.get_random(key.data(), key.size());
  if (std::cmp_not_equal(filled, key.size())) {
    return Error{.code = ErrorCode::kHostIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "getrandom did not fill the journal key"};
  }
  return key;
}

std::vector<std::byte> journal_key_space(const JournalKey& key) {
  const std::vector<std::byte> value = value_of(key);
  const std::array<XattrEntry, 1> entries{
      XattrEntry{.name = std::string{kJournalKeyName}, .value = value, .read_only = false}};
  return new_xattr_spaces(entries, kEmbeddedRoom).embedded;
}

Result<std::vector<std::byte>> with_journal_key(std::span<const std::byte> space,
                                                const JournalKey& key) {
  const std::vector<std::byte> value = value_of(key);
  const ExtendedAttributeSpaces current{.embedded = {space.begin(), space.end()}, .icb = {}};
  Result<ExtendedAttributeSpaces> added =
      with_xattr(current, kJournalKeyName, std::span<const std::byte>{value}, kEmbeddedRoom);
  ExtendedAttributeSpaces* spaces = added.value_or_null();
  if (spaces == nullptr) {
    return *added.error_if_failed();
  }
  if (!spaces->icb.empty()) {
    return Error{.code = ErrorCode::kTooBig,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the journal key does not fit in the File Entry"};
  }
  return std::move(spaces->embedded);
}

Result<std::optional<JournalKey>> find_journal_key(std::span<const std::byte> space) {
  Result<std::optional<std::vector<std::byte>>> found = find_xattr_value(space, kJournalKeyName);
  std::optional<std::vector<std::byte>>* value = found.value_or_null();
  if (value == nullptr) {
    return *found.error_if_failed();
  }
  if (!value->has_value()) {
    return std::optional<JournalKey>{};
  }
  const std::vector<std::byte>& bytes = **value;
  if (bytes.size() != kJournalKeyValueBytes) {
    return unsupported("the journal key attribute has an unexpected length");
  }
  if (bytes.front() != kJournalKeyVersion) {
    return unsupported("the journal key has an unknown format version");
  }
  JournalKey key{};
  std::ranges::copy(std::span{bytes}.subspan(1), key.begin());
  return std::optional<JournalKey>{key};
}

std::optional<MetadataEntries> metadata_entries_of(const VolumeLayout& layout) {
  const auto metadata = std::ranges::find_if(layout.partitions, [](const PartitionEntry& entry) {
    return entry.metadata_payload.has_value();
  });
  if (metadata == layout.partitions.end()) {
    return std::nullopt;
  }
  const MetadataPartitionMapPayload payload =
      metadata->metadata_payload.value_or(MetadataPartitionMapPayload{});
  const auto physical =
      std::ranges::find(layout.partitions, payload.metadata_file_icb.partition_reference_number,
                        &PartitionEntry::reference_number);
  if (physical == layout.partitions.end()) {
    return std::nullopt;
  }
  return MetadataEntries{.partition_start = physical->starting_location,
                         .file_block = payload.metadata_file_icb.logical_block_number,
                         .mirror_block = payload.metadata_mirror_file_icb.logical_block_number,
                         .physical_reference = physical->reference_number,
                         .metadata_reference = metadata->reference_number};
}

Result<std::optional<JournalKey>> read_journal_key(DeviceSession& session,
                                                   const MetadataEntries& entries,
                                                   bool is_using_mirror) {
  const std::uint32_t block = is_using_mirror ? entries.mirror_block : entries.file_block;
  std::vector<std::byte> raw(kLogicalBlockSize);
  const Result<std::size_t> read = session.read10(entries.partition_start + block, 1, raw);
  if (read.value_or_null() == nullptr) {
    return *read.error_if_failed();
  }
  Result<std::unique_ptr<Descriptor>> parsed = DescriptorFactory::parse(raw, block);
  std::unique_ptr<Descriptor>* descriptor = parsed.value_or_null();
  if (descriptor == nullptr) {
    return *parsed.error_if_failed();
  }
  const auto* entry = dynamic_cast<const ExtendedFileEntry*>(descriptor->get());
  if (entry == nullptr) {
    return unsupported("the Metadata File entry is not an Extended File Entry");
  }
  return find_journal_key(entry->extended_attributes);
}

std::string journal_key_name(const JournalKey& key) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string name;
  for (const std::byte value : key) {
    const auto number = std::to_integer<unsigned int>(value);
    name.push_back(kDigits[number >> 4U]);
    name.push_back(kDigits[number & 0x0FU]);
  }
  return name;
}

}  // namespace rurifs
