#include "rurifs/fs/metadata_tree.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include "rurifs/common/types.hpp"

namespace rurifs {

MetadataTree::MetadataTree(NodeMap nodes, std::shared_ptr<const Node> root)
    : root_(std::move(root)), node_count_(nodes.size()) {
  std::vector<NodeMap> split(kBucketCount);
  for (auto& [ino, node] : nodes) {
    split[ino % kBucketCount].emplace(ino, std::move(node));
  }
  buckets_.reserve(kBucketCount);
  for (NodeMap& bucket : split) {
    buckets_.push_back(std::make_shared<const NodeMap>(std::move(bucket)));
  }
}

std::span<const std::shared_ptr<const MetadataTree::NodeMap>> MetadataTree::buckets()
    const noexcept {
  return buckets_;
}

MetadataTree MetadataTree::with_nodes(std::span<const std::shared_ptr<const Node>> replaced,
                                      std::span<const Ino> removed) const {
  std::map<std::size_t, NodeMap> copied;
  MetadataTree next = *this;
  for (const Ino ino : removed) {
    const std::size_t index = ino % kBucketCount;
    NodeMap& bucket = copied.try_emplace(index, *buckets_[index]).first->second;
    next.node_count_ -= bucket.erase(ino);
  }
  for (const std::shared_ptr<const Node>& node : replaced) {
    const Ino ino = node->attr().ino;
    const std::size_t index = ino % kBucketCount;
    NodeMap& bucket = copied.try_emplace(index, *buckets_[index]).first->second;
    if (bucket.insert_or_assign(ino, node).second) {
      ++next.node_count_;
    }
    if (ino == kRootIno) {
      next.root_ = node;
    }
  }
  for (auto& [index, bucket] : copied) {
    next.buckets_[index] = std::make_shared<const NodeMap>(std::move(bucket));
  }
  return next;
}

std::shared_ptr<const Node> MetadataTree::shared_node(Ino ino) const {
  const NodeMap& bucket = *buckets_[ino % kBucketCount];
  const auto found = bucket.find(ino);
  if (found == bucket.end()) {
    return nullptr;
  }
  return found->second;
}

const Node* MetadataTree::node(Ino ino) const noexcept {
  const NodeMap& bucket = *buckets_[ino % kBucketCount];
  const auto found = bucket.find(ino);
  if (found == bucket.end()) {
    return nullptr;
  }
  return found->second.get();
}

const Node* MetadataTree::root() const noexcept { return root_.get(); }

std::uint64_t MetadataTree::node_count() const noexcept { return node_count_; }

std::vector<Ino> MetadataTree::inodes() const {
  std::vector<Ino> numbers;
  numbers.reserve(node_count_);
  for (const std::shared_ptr<const NodeMap>& bucket : buckets_) {
    for (const Ino ino : std::views::keys(*bucket)) {
      numbers.push_back(ino);
    }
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

std::shared_ptr<const MetadataTree> Snapshot::version() const noexcept { return version_; }

Snapshot SnapshotSource::acquire() const noexcept {
  return Snapshot{current_.load(std::memory_order_acquire)};
}

void SnapshotSource::publish(std::shared_ptr<const MetadataTree> version) noexcept {
  current_.store(std::move(version), std::memory_order_release);
}

}  // namespace rurifs
