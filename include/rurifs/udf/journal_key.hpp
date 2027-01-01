#ifndef RURIFS_UDF_JOURNAL_KEY_HPP
#define RURIFS_UDF_JOURNAL_KEY_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/udf/metadata_committer.hpp"

namespace rurifs {

[[nodiscard]] Result<JournalKey> make_journal_key(FileCalls& calls);
[[nodiscard]] std::vector<std::byte> journal_key_space(const JournalKey& key);
[[nodiscard]] Result<std::vector<std::byte>> with_journal_key(std::span<const std::byte> space,
                                                              const JournalKey& key);
[[nodiscard]] Result<std::optional<JournalKey>> find_journal_key(std::span<const std::byte> space);

struct MetadataEntries {
  Lba partition_start = 0;
  std::uint32_t file_block = 0;
  std::uint32_t mirror_block = 0;
  PartitionRef physical_reference = 0;
  PartitionRef metadata_reference = 0;
};

[[nodiscard]] std::optional<MetadataEntries> metadata_entries_of(const VolumeLayout& layout);
[[nodiscard]] Result<std::optional<JournalKey>> read_journal_key(DeviceSession& session,
                                                                 const MetadataEntries& entries,
                                                                 bool is_using_mirror);
[[nodiscard]] std::string journal_key_name(const JournalKey& key);

}  // namespace rurifs

#endif  // RURIFS_UDF_JOURNAL_KEY_HPP
