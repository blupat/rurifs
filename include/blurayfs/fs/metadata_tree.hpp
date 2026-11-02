#ifndef BLURAYFS_FS_METADATA_TREE_HPP
#define BLURAYFS_FS_METADATA_TREE_HPP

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

#include "blurayfs/common/types.hpp"

namespace blurayfs {

// `FileKind` と `Timestamps` は `blurayfs/common/types.hpp` にある。dump レイヤーの
// 表示用ツリーが、ファイルシステムレイヤーへ依存せずに同じ値を扱えるようにするため
// である (F-11)。

struct InodeAttr {
  Ino ino = 0;
  FileKind kind = FileKind::kUnsupported;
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
       std::shared_ptr<const ExtendedAttributeSpaces> xattr_spaces) noexcept
      : attr_(attr),
        children_(std::move(children)),
        content_(std::move(content)),
        xattr_spaces_(std::move(xattr_spaces)),
        covered_length_(covered_length),
        has_named_streams_(has_named_streams) {}

  [[nodiscard]] const InodeAttr& attr() const noexcept { return attr_; }

  [[nodiscard]] std::span<const DirEntry> children() const noexcept { return children_; }

  [[nodiscard]] const FileContent& content() const noexcept { return content_; }

  [[nodiscard]] std::uint64_t covered_length() const noexcept { return covered_length_; }

  [[nodiscard]] const ExtendedAttributeSpaces* xattr_spaces() const noexcept {
    return xattr_spaces_.get();
  }

  [[nodiscard]] bool has_named_streams() const noexcept { return has_named_streams_; }

 private:
  InodeAttr attr_;
  std::vector<DirEntry> children_;
  FileContent content_;
  std::shared_ptr<const ExtendedAttributeSpaces> xattr_spaces_;
  std::uint64_t covered_length_ = 0;
  bool has_named_streams_ = false;
};

class MetadataTree {
 public:
  MetadataTree(std::unordered_map<Ino, std::shared_ptr<const Node>> nodes,
               std::shared_ptr<const Node> root) noexcept
      : nodes_(std::move(nodes)), root_(std::move(root)) {}

  [[nodiscard]] const Node* node(Ino ino) const noexcept;

  [[nodiscard]] const Node* root() const noexcept;

  [[nodiscard]] std::uint64_t node_count() const noexcept;

  [[nodiscard]] std::vector<Ino> inodes() const;

 private:
  std::unordered_map<Ino, std::shared_ptr<const Node>> nodes_;
  std::shared_ptr<const Node> root_;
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

 private:
  std::shared_ptr<const MetadataTree> version_;
};

class SnapshotSource {
 public:
  SnapshotSource() noexcept = default;

  explicit SnapshotSource(std::shared_ptr<const MetadataTree> version) noexcept
      : current_(std::move(version)) {}

  [[nodiscard]] Snapshot acquire() const noexcept;

 private:
  // `std::atomic<std::shared_ptr<T>>` を使う。`std::atomic_load(&shared_ptr)` は
  // C++20 で非推奨であり、置き換え先はこちらである。
  std::atomic<std::shared_ptr<const MetadataTree>> current_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_FS_METADATA_TREE_HPP
