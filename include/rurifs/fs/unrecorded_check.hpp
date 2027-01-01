#ifndef RURIFS_FS_UNRECORDED_CHECK_HPP
#define RURIFS_FS_UNRECORDED_CHECK_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/partition_mapper.hpp"

namespace rurifs {

struct UnrecordedFiles {
  std::uint64_t count = 0;
  std::vector<std::string> first_paths;
};

inline constexpr std::size_t kReportedUnrecordedPaths = 5;

[[nodiscard]] bool refers_to_unrecorded(std::span<const FileExtent> extents,
                                        const PartitionMapper& partitions,
                                        const RecordedRangeMap& range);

[[nodiscard]] UnrecordedFiles find_files_referencing_unrecorded(const MetadataTree& tree,
                                                                const PartitionMapper& partitions,
                                                                const RecordedRangeMap& range,
                                                                std::size_t max_paths);

void report_files_referencing_unrecorded(Logger& logger, const UnrecordedFiles& found);

}  // namespace rurifs

#endif  // RURIFS_FS_UNRECORDED_CHECK_HPP
