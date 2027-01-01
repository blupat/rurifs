#ifndef RURIFS_FS_EXTENT_EDIT_HPP
#define RURIFS_FS_EXTENT_EDIT_HPP

#include <cstdint>
#include <span>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/metadata_committer.hpp"

namespace rurifs {

struct ByteRange {
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
};

[[nodiscard]] std::uint64_t covered_end(std::span<const FileExtent> extents) noexcept;

[[nodiscard]] std::vector<FileExtent> cut_extents(std::span<const FileExtent> extents,
                                                  std::uint64_t size);

[[nodiscard]] std::vector<FileExtent> extend_last_to_block(std::span<const FileExtent> extents);

[[nodiscard]] std::vector<FileExtent> set_hole(std::span<const FileExtent> extents,
                                               std::uint64_t begin, std::uint64_t end);

[[nodiscard]] std::vector<ByteRange> holes_in(std::span<const FileExtent> extents,
                                              std::uint64_t begin, std::uint64_t end);

[[nodiscard]] std::vector<FileExtent> place_extents(std::span<const FileExtent> extents,
                                                    std::span<const FileExtent> placed);

[[nodiscard]] std::uint64_t unplaced_bytes(std::span<const FileExtent> extents,
                                           std::span<const ByteRange> ranges) noexcept;
[[nodiscard]] std::uint64_t unplaced_in(const Node& node, std::span<const ByteRange> ranges);
[[nodiscard]] std::vector<FileExtent> extents_of(const Node* node);
[[nodiscard]] std::vector<BlockRange> released_blocks(std::span<const FileExtent> before,
                                                      std::span<const FileExtent> after,
                                                      PartitionRef physical);

}  // namespace rurifs

#endif  // RURIFS_FS_EXTENT_EDIT_HPP
