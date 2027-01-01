#ifndef RURIFS_DUMP_DESCRIPTOR_LAYOUT_HPP
#define RURIFS_DUMP_DESCRIPTOR_LAYOUT_HPP

#include <cstddef>
#include <span>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/dump/reporter.hpp"

namespace rurifs {

[[nodiscard]] std::vector<AnnotatedBlock> annotate_block(std::span<const std::byte> block, Lba lba);

}  // namespace rurifs

#endif  // RURIFS_DUMP_DESCRIPTOR_LAYOUT_HPP
