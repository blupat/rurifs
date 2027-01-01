#ifndef RURIFS_DUMP_TREE_VIEW_HPP
#define RURIFS_DUMP_TREE_VIEW_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/dump/reporter.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/partition_mapper.hpp"

namespace rurifs {

struct TreeView {
  TreeNode root;

  std::uint64_t files_referencing_unrecorded = 0;
};

[[nodiscard]] TreeView build_tree_view(const MetadataTree& tree, const PartitionMapper& partitions,
                                       const RecordedRangeMap* range);

[[nodiscard]] TreeView build_tree_view(const MetadataTree& tree, const PartitionMapper& partitions,
                                       const RecordedRangeMap* range, const Node& root,
                                       std::string name);

[[nodiscard]] const Node* resolve_path(const MetadataTree& tree, std::string_view path);

[[nodiscard]] XattrTarget build_xattr_target(const Node& node, std::string path, Logger& logger);

[[nodiscard]] XattrDump build_xattr_dump(const MetadataTree& tree, Logger& logger);

}  // namespace rurifs

#endif  // RURIFS_DUMP_TREE_VIEW_HPP
