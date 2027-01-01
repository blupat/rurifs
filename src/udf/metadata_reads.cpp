#include "rurifs/udf/metadata_reads.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace rurifs {

namespace {

std::uint64_t ecc_block_of(Lba lba) noexcept { return lba / kLogicalBlocksPerEccBlock; }

}  // namespace

MetadataReads::MetadataReads(DeviceSession& session) noexcept : session_(session) {}

void MetadataReads::prepare(std::vector<Lba> lbas) {
  std::ranges::sort(lbas);
  const auto repeated = std::ranges::unique(lbas);
  lbas.erase(repeated.begin(), repeated.end());
  const std::uint64_t max_ecc_blocks =
      std::max<std::uint64_t>(1, session_.max_transfer_blocks() / kLogicalBlocksPerEccBlock);
  std::size_t begin = 0;
  for (std::size_t end = 1; end <= lbas.size(); ++end) {
    if (end < lbas.size() && ecc_block_of(lbas[end]) <= ecc_block_of(lbas[end - 1]) + 1 &&
        ecc_block_of(lbas[end]) < ecc_block_of(lbas[begin]) + max_ecc_blocks) {
      continue;
    }
    read_batch(std::span{lbas}.subspan(begin, end - begin));
    begin = end;
  }
}

Result<std::vector<std::byte>> MetadataReads::take(Lba lba) {
  auto held = held_.extract(lba);
  if (!held.empty()) {
    return std::move(held.mapped());
  }
  std::vector<std::byte> block(kLogicalBlockSize);
  const Result<std::size_t> read = session_.read10(lba, 1, block);
  if (read.value_or_null() == nullptr) {
    return *read.error_if_failed();
  }
  return block;
}

void MetadataReads::read_batch(std::span<const Lba> lbas) {
  const Lba first = ecc_block_of(lbas.front()) * kLogicalBlocksPerEccBlock;
  const Lba end = (ecc_block_of(lbas.back()) + 1) * kLogicalBlocksPerEccBlock;
  std::vector<std::byte> image((end - first) * kLogicalBlockSize);
  const Result<std::size_t> read =
      session_.read10(first, static_cast<std::uint16_t>(end - first), image);
  // 読めなければ持たない。要るブロックは take() が 1 つずつ読む。
  if (read.value_or_null() == nullptr) {
    return;
  }
  for (const Lba lba : lbas) {
    const std::span<const std::byte> block =
        std::span{image}.subspan((lba - first) * kLogicalBlockSize, kLogicalBlockSize);
    held_.insert_or_assign(lba, std::vector<std::byte>(block.begin(), block.end()));
  }
}

}  // namespace rurifs
