#include "rurifs/udf/logical_formatter.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "rurifs/block/chunk.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/disc_layout.hpp"

namespace rurifs {
namespace {

Result<void> write_region(DeviceSession& session, const FormatRegion& region,
                          std::size_t chunk_bytes) {
  const std::span<const std::byte> data{region.data};
  for (std::size_t offset = 0; offset < data.size(); offset += chunk_bytes) {
    const Result<void> written =
        session.write12(region.start + (offset / kLogicalBlockSize),
                        data.subspan(offset, std::min(chunk_bytes, data.size() - offset)));
    const Error* failure = written.error_if_failed();
    if (failure != nullptr) {
      return *failure;
    }
  }
  if (!region.sync_after) {
    return {};
  }
  return session.synchronize_cache();
}

}  // namespace

Result<void> LogicalFormatter::format(DeviceSession& session, MediaType media,
                                      const FormatIdentity& identity) {
  const Result<Capacity> capacity = session.read_capacity();
  const Capacity* read = capacity.value_or_null();
  if (read == nullptr) {
    return *capacity.error_if_failed();
  }
  const Result<DiscLayout> layout = compute_disc_layout(media, read->last_lba + 1);
  const DiscLayout* planned = layout.value_or_null();
  if (planned == nullptr) {
    return *layout.error_if_failed();
  }
  const Result<std::vector<FormatRegion>> regions = build_format_regions(*planned, identity);
  const std::vector<FormatRegion>* built = regions.value_or_null();
  if (built == nullptr) {
    return *regions.error_if_failed();
  }

  const std::uint32_t max_blocks = session.max_transfer_blocks();
  const Result<TransferUnit> unit = TransferUnit::create(
      ChunkSize::from_bytes(std::size_t{max_blocks} * kLogicalBlockSize), max_blocks);
  const TransferUnit* transfer = unit.value_or_null();
  if (transfer == nullptr) {
    return *unit.error_if_failed();
  }

  for (const Lba split : planned->track_splits) {
    const Result<void> reserved = session.reserve_track(split);
    const Error* reserve_failure = reserved.error_if_failed();
    if (reserve_failure != nullptr) {
      return *reserve_failure;
    }
  }
  for (const FormatRegion& region : *built) {
    const Result<void> written = write_region(session, region, transfer->bytes());
    const Error* write_failure = written.error_if_failed();
    if (write_failure != nullptr) {
      return *write_failure;
    }
  }
  return {};
}

}  // namespace rurifs
