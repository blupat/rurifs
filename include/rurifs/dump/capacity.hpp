#ifndef RURIFS_DUMP_CAPACITY_HPP
#define RURIFS_DUMP_CAPACITY_HPP

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/dump/reporter.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/partition_mapper.hpp"

namespace rurifs {

[[nodiscard]] CapacityStats compute_capacity(const MetadataTree& tree,
                                             const PartitionMapper& partitions,
                                             const RecordedRangeMap& range);

}  // namespace rurifs

#endif  // RURIFS_DUMP_CAPACITY_HPP
