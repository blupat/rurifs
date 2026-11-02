#include "blurayfs/fs/unrecorded_check.hpp"

#include <algorithm>
#include <source_location>
#include <variant>

namespace blurayfs {
namespace {

struct Walk {
  const MetadataTree& tree;
  const PartitionMapper& partitions;
  const RecordedRangeMap& range;
  std::size_t max_paths;
  UnrecordedFiles found;

  // いま辿っている枝の祖先の ino。循環したツリーを渡されたときに打ち切るために持つ。
  std::vector<Ino> ancestors;
};

[[nodiscard]] bool extent_refers_to_unrecorded(const FileExtent& extent,
                                               const PartitionMapper& partitions,
                                               const RecordedRangeMap& range) {
  if (extent.kind != ExtentKind::kRecorded) {
    return false;
  }
  const Result<Lba> physical = partitions.to_physical(extent.location);
  const Lba* start = physical.value_or_null();
  if (start == nullptr) {
    // 写せなかったことは `ParseFailureLog` に残っている。ここで別に数えない。
    return false;
  }
  const std::uint64_t blocks = (extent.length + kLogicalBlockSize - 1) / kLogicalBlockSize;
  return !range.is_recorded(*start, blocks);
}

[[nodiscard]] std::string child_path(const std::string& parent, const std::string& name) {
  if (parent == "/") {
    return parent + name;
  }
  return parent + "/" + name;
}

void visit(Walk& walk, const Node& node, const std::string& path) {
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content());
  if (extents != nullptr && refers_to_unrecorded(*extents, walk.partitions, walk.range)) {
    ++walk.found.count;
    if (walk.found.first_paths.size() < walk.max_paths) {
      walk.found.first_paths.push_back(path);
    }
  }

  walk.ancestors.push_back(node.attr().ino);
  for (const DirEntry& entry : node.children()) {
    const Node* child = walk.tree.node(entry.ino);
    if (child == nullptr) {
      continue;
    }
    if (std::ranges::find(walk.ancestors, entry.ino) != walk.ancestors.end()) {
      continue;
    }
    visit(walk, *child, child_path(path, entry.name));
  }
  walk.ancestors.pop_back();
}

}  // namespace

bool refers_to_unrecorded(std::span<const FileExtent> extents, const PartitionMapper& partitions,
                          const RecordedRangeMap& range) {
  return std::ranges::any_of(extents, [&partitions, &range](const FileExtent& extent) {
    return extent_refers_to_unrecorded(extent, partitions, range);
  });
}

UnrecordedFiles find_files_referencing_unrecorded(const MetadataTree& tree,
                                                  const PartitionMapper& partitions,
                                                  const RecordedRangeMap& range,
                                                  std::size_t max_paths) {
  const Node* root = tree.root();
  if (root == nullptr) {
    return UnrecordedFiles{};
  }
  Walk walk{.tree = tree,
            .partitions = partitions,
            .range = range,
            .max_paths = max_paths,
            .found = UnrecordedFiles{},
            .ancestors = {}};
  visit(walk, *root, "/");
  return std::move(walk.found);
}

void report_files_referencing_unrecorded(Logger& logger, const UnrecordedFiles& found) {
  if (found.count == 0) {
    return;
  }
  const std::source_location location = std::source_location::current();
  logger.log(LogLevel::kWarn, location,
             std::to_string(found.count) + " files reference unrecorded areas");
  for (const std::string& path : found.first_paths) {
    logger.log(LogLevel::kWarn, location, "  " + path);
  }
  if (found.count > found.first_paths.size()) {
    logger.log(LogLevel::kWarn, location,
               "  ... " + std::to_string(found.count - found.first_paths.size()) +
                   " more (truncated; see blurayfs-dump --section=tree)");
  }
}

}  // namespace blurayfs
