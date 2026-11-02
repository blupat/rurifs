#ifndef BLURAYFS_DUMP_DESCRIPTOR_LAYOUT_HPP
#define BLURAYFS_DUMP_DESCRIPTOR_LAYOUT_HPP

#include <cstddef>
#include <span>
#include <vector>

#include "blurayfs/common/types.hpp"
#include "blurayfs/dump/reporter.hpp"

namespace blurayfs {

[[nodiscard]] std::vector<AnnotatedBlock> annotate_block(std::span<const std::byte> block, Lba lba);

}  // namespace blurayfs

#endif  // BLURAYFS_DUMP_DESCRIPTOR_LAYOUT_HPP
