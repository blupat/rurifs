#include "blurayfs/dump/tree_view.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/fs/unrecorded_check.hpp"
#include "blurayfs/udf/extended_attribute.hpp"
#include "blurayfs/udf/xattr_mapper.hpp"

namespace blurayfs {

namespace {

struct Walk {
  const MetadataTree& tree;
  const PartitionMapper& partitions;
  const RecordedRangeMap* range;
  std::uint64_t unrecorded_files = 0;

  // いま辿っている枝の祖先の ino。循環したツリーを渡されたときに打ち切るために持つ。
  std::vector<Ino> ancestors;
};

[[nodiscard]] bool counts_as_unrecorded(const Walk& walk, std::span<const FileExtent> extents) {
  if (walk.range == nullptr) {
    // 記録済み範囲を読めなかった。数えないことを 0 件と区別するのは呼び出し側である。
    return false;
  }
  return refers_to_unrecorded(extents, walk.partitions, *walk.range);
}

void fill_content(Walk& walk, const FileContent& content, TreeNode& out) {
  const auto* extents = std::get_if<std::vector<FileExtent>>(&content);
  if (extents != nullptr) {
    out.extents = *extents;
    out.refers_to_unrecorded = counts_as_unrecorded(walk, *extents);
    if (out.refers_to_unrecorded) {
      // エクステントが何件外を指していても、数えるのはファイルの数である。
      ++walk.unrecorded_files;
    }
    return;
  }
  const auto* target = std::get_if<SymlinkTarget>(&content);
  if (target != nullptr) {
    out.symlink_target = *target;
    return;
  }
  // embedded data (`EmbeddedData`) は実体が ICB の中にあり、エクステントも
  // リンク先も持たない。表示する所在が無いため何も入れない。
}

[[nodiscard]] TreeNode convert(Walk& walk, const Node& node, std::string name, bool hidden);

void append_children(Walk& walk, const Node& node, TreeNode& out) {
  for (const DirEntry& entry : node.children()) {
    const Node* child = walk.tree.node(entry.ino);
    if (child == nullptr) {
      // 名前はあるが本体が無い。ツリーを直接組み立てた値でのみ起こる。
      continue;
    }
    if (std::ranges::find(walk.ancestors, entry.ino) != walk.ancestors.end()) {
      continue;
    }
    out.children.push_back(convert(walk, *child, entry.name, entry.hidden));
  }
}

TreeNode convert(Walk& walk, const Node& node, std::string name, bool hidden) {
  const InodeAttr& attr = node.attr();
  TreeNode out{
      .name = std::move(name),
      .ino = attr.ino,
      .kind = attr.kind,
      .size = attr.size,
      .hidden = hidden,
      .link_count = attr.link_count,
      .uid = attr.uid,
      .gid = attr.gid,
      .mode = attr.mode,
      .blocks = attr.blocks,
      .has_named_streams = node.has_named_streams(),
      .covered_length = node.covered_length(),
      // 解決できた範囲がファイル長に届いていない (F-02)。
      .extents_truncated = node.covered_length() < attr.size,
      .refers_to_unrecorded = false,
      .times = attr.times,
      // 内容と子は、属性から決まらない。この直後に fill_content() と
      // append_children() が埋める。
      .extents = {},
      .symlink_target = std::nullopt,
      .children = {},
  };
  fill_content(walk, node.content(), out);
  walk.ancestors.push_back(attr.ino);
  append_children(walk, node, out);
  walk.ancestors.pop_back();
  return out;
}

// --- パス解決と Extended Attribute ------------------------------------------------------

[[nodiscard]] const DirEntry* find_child(std::span<const DirEntry> children,
                                         std::string_view name) noexcept {
  for (const DirEntry& entry : children) {
    if (entry.name == name) {
      return &entry;
    }
  }
  return nullptr;
}

[[nodiscard]] std::vector<std::string_view> split_path(std::string_view path) {
  std::vector<std::string_view> components;
  std::size_t start = 0;
  while (start < path.size()) {
    const std::size_t separator = path.find('/', start);
    const std::size_t end = separator == std::string_view::npos ? path.size() : separator;
    if (end > start) {
      components.push_back(path.substr(start, end - start));
    }
    start = end + 1;
  }
  return components;
}

struct XattrTools {
  const ExtendedAttributeParser& parser;
  const XattrMapper& mapper;

  ParseFailureLog& discarded;
};

void append_attributes(const XattrTools& tools, std::vector<RawExtendedAttribute>& out,
                       std::span<const std::byte> space, ExtendedAttributeSpace origin,
                       std::string_view path) {
  if (space.empty()) {
    return;
  }
  // 位置は `Node` が持っていない。記録先が捨て場であるため影響しない。
  std::vector<RawExtendedAttribute> parsed =
      tools.parser.parse(space, origin, LogicalBlockAddress{}, tools.discarded, path);
  out.insert(out.end(), std::make_move_iterator(parsed.begin()),
             std::make_move_iterator(parsed.end()));
}

[[nodiscard]] XattrTarget make_xattr_target(const XattrTools& tools, const Node& node,
                                            std::string path) {
  XattrTarget target{.path = std::move(path),
                     .ino = node.attr().ino,
                     .kind = node.attr().kind,
                     .raw = {},
                     .mapped = {}};
  const ExtendedAttributeSpaces* spaces = node.xattr_spaces();
  if (spaces != nullptr) {
    append_attributes(tools, target.raw, spaces->embedded, ExtendedAttributeSpace::kEmbedded,
                      target.path);
    append_attributes(tools, target.raw, spaces->icb, ExtendedAttributeSpace::kIcb, target.path);
  }
  target.mapped = tools.mapper.map(target.raw, LogicalBlockAddress{}, tools.discarded, target.path);
  return target;
}

struct XattrWalk {
  const MetadataTree& tree;
  const XattrTools& tools;
  XattrDump dump;

  std::unordered_set<Ino> visited;
};

[[nodiscard]] std::string join_path(std::string_view parent, std::string_view name) {
  std::string path{parent};
  if (!path.ends_with('/')) {
    path += '/';
  }
  path += name;
  return path;
}

void scan_xattr(XattrWalk& walk, const Node& node, const std::string& path);

void scan_xattr_child(XattrWalk& walk, const DirEntry& entry, const std::string& path) {
  const Node* child = walk.tree.node(entry.ino);
  if (child == nullptr) {
    // ツリーを直接組み立てた値でのみ起こる。
    return;
  }
  scan_xattr(walk, *child, join_path(path, entry.name));
}

void scan_xattr(XattrWalk& walk, const Node& node, const std::string& path) {
  if (!walk.visited.insert(node.attr().ino).second) {
    return;
  }
  ++walk.dump.scanned_files;
  XattrTarget target = make_xattr_target(walk.tools, node, path);
  if (!target.raw.empty()) {
    walk.dump.targets.push_back(std::move(target));
  }
  for (const DirEntry& entry : node.children()) {
    scan_xattr_child(walk, entry, path);
  }
}

}  // namespace

TreeView build_tree_view(const MetadataTree& tree, const PartitionMapper& partitions,
                         const RecordedRangeMap* range) {
  const Node* root = tree.root();
  if (root == nullptr) {
    // `MetadataTree` の不変条件では起こらない。直接組み立てた値のためだけに残す。
    return TreeView{.root = TreeNode{}, .files_referencing_unrecorded = 0};
  }
  return build_tree_view(tree, partitions, range, *root, "/");
}

TreeView build_tree_view(const MetadataTree& tree, const PartitionMapper& partitions,
                         const RecordedRangeMap* range, const Node& root, std::string name) {
  Walk walk{.tree = tree,
            .partitions = partitions,
            .range = range,
            .unrecorded_files = 0,
            .ancestors = {}};
  TreeNode converted = convert(walk, root, std::move(name), false);
  return TreeView{.root = std::move(converted),
                  .files_referencing_unrecorded = walk.unrecorded_files};
}

const Node* resolve_path(const MetadataTree& tree, std::string_view path) {
  const Node* current = tree.root();
  for (const std::string_view component : split_path(path)) {
    if (current == nullptr) {
      return nullptr;
    }
    const DirEntry* entry = find_child(current->children(), component);
    if (entry == nullptr) {
      return nullptr;
    }
    current = tree.node(entry->ino);
  }
  return current;
}

XattrTarget build_xattr_target(const Node& node, std::string path, Logger& logger) {
  const ExtendedAttributeParser parser(logger);
  const XattrMapper mapper(logger);
  ParseFailureLog discarded{0};
  const XattrTools tools{.parser = parser, .mapper = mapper, .discarded = discarded};
  return make_xattr_target(tools, node, std::move(path));
}

XattrDump build_xattr_dump(const MetadataTree& tree, Logger& logger) {
  const ExtendedAttributeParser parser(logger);
  const XattrMapper mapper(logger);
  ParseFailureLog discarded{0};
  const XattrTools tools{.parser = parser, .mapper = mapper, .discarded = discarded};
  XattrWalk walk{.tree = tree, .tools = tools, .dump = XattrDump{}, .visited = {}};
  const Node* root = tree.root();
  if (root == nullptr) {
    // `MetadataTree` の不変条件では起こらない。直接組み立てた値のためだけに残す。
    return XattrDump{};
  }
  scan_xattr(walk, *root, "/");
  return std::move(walk.dump);
}

}  // namespace blurayfs
