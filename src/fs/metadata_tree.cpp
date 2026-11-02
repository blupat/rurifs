#include "blurayfs/fs/metadata_tree.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <ranges>
#include <vector>

#include "blurayfs/common/types.hpp"

namespace blurayfs {

const Node* MetadataTree::node(Ino ino) const noexcept {
  const auto found = nodes_.find(ino);
  if (found == nodes_.end()) {
    return nullptr;
  }
  return found->second.get();
}

const Node* MetadataTree::root() const noexcept { return root_.get(); }

std::uint64_t MetadataTree::node_count() const noexcept { return nodes_.size(); }

std::vector<Ino> MetadataTree::inodes() const {
  std::vector<Ino> numbers;
  numbers.reserve(nodes_.size());
  for (const Ino ino : std::views::keys(nodes_)) {
    numbers.push_back(ino);
  }
  return numbers;
}

const Node* Snapshot::node(Ino ino) const noexcept {
  if (version_ == nullptr) {
    return nullptr;
  }
  return version_->node(ino);
}

const Node* Snapshot::root() const noexcept {
  if (version_ == nullptr) {
    return nullptr;
  }
  return version_->root();
}

std::uint64_t Snapshot::node_count() const noexcept {
  if (version_ == nullptr) {
    return 0;
  }
  return version_->node_count();
}

std::vector<Ino> Snapshot::inodes() const {
  if (version_ == nullptr) {
    return {};
  }
  return version_->inodes();
}

Snapshot SnapshotSource::acquire() const noexcept {
  return Snapshot{current_.load(std::memory_order_acquire)};
}

}  // namespace blurayfs
