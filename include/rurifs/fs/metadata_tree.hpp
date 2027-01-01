#ifndef RURIFS_FS_METADATA_TREE_HPP
#define RURIFS_FS_METADATA_TREE_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/types.hpp"

namespace rurifs {

// `FileKind` と `Timestamps` は `rurifs/common/types.hpp` にある。dump レイヤーの
// 表示用ツリーが、ファイルシステムレイヤーへ依存せずに同じ値を扱えるようにするため
// である (F-11)。

struct InodeAttr {
  Ino ino = 0;
  FileKind kind = FileKind::kUnsupported;
  bool is_hidden = false;
  std::uint64_t size = 0;
  std::uint32_t link_count = 1;
  std::uint32_t mode = 0;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::uint64_t rdev = 0;
  std::uint64_t blocks = 0;
  Timestamps times;
};

struct DirEntry {
  std::string name;
  Ino ino = 0;
  FileKind kind = FileKind::kUnsupported;
  bool hidden = false;
  std::uint32_t unique_id = 0;
};

// ディレクトリの中の名前 1 つを指す
struct DirectoryName {
  Ino directory = 0;
  std::string name;

  [[nodiscard]] bool operator==(const DirectoryName&) const = default;
};

using EmbeddedData = std::vector<std::byte>;

using SymlinkTarget = std::string;

using FileContent = std::variant<EmbeddedData,             // embedded data (F-02)
                                 std::vector<FileExtent>,  // 外部エクステント列
                                 SymlinkTarget>;           // 復元済みの POSIX パス文字列 (F-02)

class Node {
 public:
  Node(InodeAttr attr, std::vector<DirEntry> children, FileContent content,
       std::uint64_t covered_length, bool has_named_streams,
       std::shared_ptr<const ExtendedAttributeSpaces> xattr_spaces,
       const LogicalBlockAddress& icb = {}) noexcept
      : attr_(attr),
        children_(std::move(children)),
        content_(std::move(content)),
        xattr_spaces_(std::move(xattr_spaces)),
        covered_length_(covered_length),
        has_named_streams_(has_named_streams),
        icb_(icb) {}

  [[nodiscard]] const InodeAttr& attr() const noexcept { return attr_; }

  [[nodiscard]] std::span<const DirEntry> children() const noexcept { return children_; }

  [[nodiscard]] const FileContent& content() const noexcept { return content_; }

  [[nodiscard]] std::uint64_t covered_length() const noexcept { return covered_length_; }

  [[nodiscard]] const ExtendedAttributeSpaces* xattr_spaces() const noexcept {
    return xattr_spaces_.get();
  }

  [[nodiscard]] bool has_named_streams() const noexcept { return has_named_streams_; }

  [[nodiscard]] const LogicalBlockAddress& icb() const noexcept { return icb_; }

 private:
  InodeAttr attr_;
  std::vector<DirEntry> children_;
  FileContent content_;
  std::shared_ptr<const ExtendedAttributeSpaces> xattr_spaces_;
  std::uint64_t covered_length_ = 0;
  bool has_named_streams_ = false;
  LogicalBlockAddress icb_;
};

class MetadataTree {
 public:
  using NodeMap = std::unordered_map<Ino, std::shared_ptr<const Node>>;

  MetadataTree(NodeMap nodes, std::shared_ptr<const Node> root);

  [[nodiscard]] const Node* node(Ino ino) const noexcept;

  [[nodiscard]] std::shared_ptr<const Node> shared_node(Ino ino) const;

  [[nodiscard]] const Node* root() const noexcept;

  [[nodiscard]] std::uint64_t node_count() const noexcept;

  [[nodiscard]] std::vector<Ino> inodes() const;

  [[nodiscard]] std::span<const std::shared_ptr<const NodeMap>> buckets() const noexcept;

  [[nodiscard]] MetadataTree with_nodes(std::span<const std::shared_ptr<const Node>> replaced,
                                        std::span<const Ino> removed = {}) const;

 private:
  static constexpr std::size_t kBucketCount = 1024;

  std::vector<std::shared_ptr<const NodeMap>> buckets_;
  std::shared_ptr<const Node> root_;
  std::uint64_t node_count_ = 0;
};

class Snapshot {
 public:
  Snapshot() noexcept = default;

  explicit Snapshot(std::shared_ptr<const MetadataTree> version) noexcept
      : version_(std::move(version)) {}

  [[nodiscard]] const Node* node(Ino ino) const noexcept;

  [[nodiscard]] const Node* root() const noexcept;

  [[nodiscard]] std::uint64_t node_count() const noexcept;

  [[nodiscard]] std::vector<Ino> inodes() const;

  [[nodiscard]] std::shared_ptr<const MetadataTree> version() const noexcept;

 private:
  std::shared_ptr<const MetadataTree> version_;
};

class SnapshotSource {
 public:
  SnapshotSource() noexcept = default;

  explicit SnapshotSource(std::shared_ptr<const MetadataTree> version) noexcept
      : current_(std::move(version)) {}

  [[nodiscard]] Snapshot acquire() const noexcept;

  void publish(std::shared_ptr<const MetadataTree> version) noexcept;

 private:
  // `std::atomic<std::shared_ptr<T>>` を使う。`std::atomic_load(&shared_ptr)` は
  // C++20 で非推奨であり、置き換え先はこちらである。
  std::atomic<std::shared_ptr<const MetadataTree>> current_;
};

}  // namespace rurifs

#endif  // RURIFS_FS_METADATA_TREE_HPP
