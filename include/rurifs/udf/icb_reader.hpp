#ifndef RURIFS_UDF_ICB_READER_HPP
#define RURIFS_UDF_ICB_READER_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/block/metadata_prefetcher.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/descriptor.hpp"

namespace rurifs {

[[nodiscard]] Result<std::unique_ptr<Descriptor>> read_icb_descriptor(
    Lba physical_lba, std::uint32_t expected_lbn, MetadataPrefetcher& prefetcher);

[[nodiscard]] FileTime to_time_point(const Timestamp& stamp) noexcept;

[[nodiscard]] Timestamp to_timestamp(FileTime time, std::int16_t utc_offset_minutes) noexcept;

[[nodiscard]] bool has_out_of_range_timezone(const Timestamp& stamp) noexcept;

[[nodiscard]] bool has_out_of_range_fields(const Timestamp& stamp) noexcept;

struct TimestampIssue {
  std::string_view field;
  std::string description;
};

void collect_timestamp_issues(std::vector<TimestampIssue>& found, std::string_view field,
                              const Timestamp& stamp);

struct CommonIcbFields {
  const IcbTag* icb_tag = nullptr;
  std::uint64_t information_length = 0;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::uint16_t link_count = 0;
  std::uint32_t permissions = 0;
  std::uint64_t unique_id = 0;
  Timestamps times;
  std::span<const std::byte> allocation_descriptors;
  std::span<const std::byte> extended_attributes;
  LogicalBlockAddress extended_attribute_icb;
  bool has_named_streams = false;
  std::vector<TimestampIssue> timestamp_issues;
};

template <typename Entry>
CommonIcbFields common_fields_of(const Entry& entry) {
  CommonIcbFields fields;
  fields.icb_tag = &entry.icb_tag;
  fields.information_length = entry.information_length;
  fields.uid = entry.uid;
  fields.gid = entry.gid;
  fields.link_count = entry.file_link_count;
  fields.permissions = entry.permissions;
  fields.unique_id = entry.unique_id;
  fields.extended_attributes = entry.extended_attributes;
  fields.extended_attribute_icb = entry.extended_attribute_icb;
  fields.times.access = to_time_point(entry.access_time);
  fields.times.modify = to_time_point(entry.modification_time);
  fields.times.attribute = to_time_point(entry.attribute_time);
  fields.times.access_invalid = has_out_of_range_fields(entry.access_time);
  fields.times.modify_invalid = has_out_of_range_fields(entry.modification_time);
  fields.times.attribute_invalid = has_out_of_range_fields(entry.attribute_time);
  collect_timestamp_issues(fields.timestamp_issues, "access", entry.access_time);
  collect_timestamp_issues(fields.timestamp_issues, "modification", entry.modification_time);
  collect_timestamp_issues(fields.timestamp_issues, "attribute", entry.attribute_time);
  fields.allocation_descriptors = entry.allocation_descriptors_or_embedded_data;
  return fields;
}

[[nodiscard]] std::optional<CommonIcbFields> icb_fields_of(const Descriptor& descriptor);

}  // namespace rurifs

#endif  // RURIFS_UDF_ICB_READER_HPP
