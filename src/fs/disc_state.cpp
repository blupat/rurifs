#include "rurifs/fs/disc_state.hpp"

#include <algorithm>
#include <set>
#include <variant>

#include "rurifs/common/checksum.hpp"

namespace rurifs {
namespace {

Lba ecc_start_of(Lba lba) { return lba - (lba % kLogicalBlocksPerEccBlock); }

const WatchedBlock* find_block(const StateRecord& state, Lba lba) {
  const auto found = std::ranges::find(state.blocks, lba, &WatchedBlock::lba);
  return found == state.blocks.end() ? nullptr : &*found;
}

// 途中のメタデータの上書きのレコードから受け入れる範囲を集める
class TailBounds {
 public:
  void operator()(const StateRecord& /*state*/) {}
  void operator()(const AppendNotice& /*notice*/) {}
  void operator()(const CandidateRecord& /*candidates*/) {}
  void operator()(const OverwriteRecord& record) {
    for (const OverwriteImage& image : record.images) {
      image_crcs.insert({image.lba, crc64(image.bytes)});
      overwritten_lbas.insert(image.lba);
    }
  }

  std::set<std::pair<Lba, std::uint64_t>> image_crcs;
  std::set<Lba> overwritten_lbas;
};

// 見張る ECC ブロック 1 つを比べる。受け入れる範囲に入らなければ項目の文を足す
void check_block(const WatchedBlock& expected, const CapturedState& current,
                 const TailBounds& bounds, std::vector<std::string>& mismatches) {
  const WatchedBlock* now = find_block(current.state, expected.lba);
  if (now == nullptr) {
    if (!bounds.overwritten_lbas.contains(expected.lba)) {
      mismatches.push_back("the block at LBA " + std::to_string(expected.lba) + " cannot be read");
    }
    return;
  }
  const bool is_known =
      now->crc == expected.crc || bounds.image_crcs.contains({expected.lba, now->crc});
  if (!is_known) {
    mismatches.push_back("the block at LBA " + std::to_string(expected.lba) + " changed");
  }
}

// BD-R の記録済みのブロックの数を比べる。BD-RE（どちらにも値が無い）では何もしない
void check_recorded(const StateRecord& base, const CapturedState& current,
                    std::vector<std::string>& mismatches) {
  if (base.recorded_blocks == std::nullopt && current.state.recorded_blocks == std::nullopt) {
    return;
  }
  const std::uint64_t before = base.recorded_blocks.value_or(0);
  const std::uint64_t now = current.state.recorded_blocks.value_or(0);
  const bool is_within = base.recorded_blocks.has_value() &&
                         current.state.recorded_blocks.has_value() && now >= before;
  if (!is_within) {
    mismatches.push_back("the recorded blocks are " + std::to_string(now) + ", fewer than " +
                         std::to_string(before));
  }
}

}  // namespace

std::vector<Lba> watched_ecc_blocks(const DiscStateSource& source) {
  std::set<Lba> blocks{ecc_start_of(source.integrity_lba)};
  for (const auto& [first, count] : source.bitmaps) {
    for (Lba lba = ecc_start_of(first); lba < first + count; lba += kLogicalBlocksPerEccBlock) {
      blocks.insert(lba);
    }
  }
  return {blocks.begin(), blocks.end()};
}

CapturedState capture_blocks(DeviceSession& session, std::span<const Lba> lbas,
                             std::optional<std::uint64_t> recorded_blocks) {
  CapturedState captured;
  captured.state.recorded_blocks = recorded_blocks;
  std::vector<std::byte> block(kEccBlockSize);
  for (const Lba lba : lbas) {
    const Result<std::size_t> read =
        session.read10_from_medium(lba, kLogicalBlocksPerEccBlock, block);
    if (read.value_or_null() == nullptr) {
      captured.unreadable.push_back(lba);
      continue;
    }
    captured.state.blocks.push_back(WatchedBlock{.lba = lba, .crc = crc64(block)});
  }
  return captured;
}

CapturedState capture_disc_state(DeviceSession& session, const DiscStateSource& source) {
  return capture_blocks(session, watched_ecc_blocks(source), source.recorded_blocks);
}

StateRecord with_images(const StateRecord& base, std::span<const EccImage> images) {
  StateRecord next = base;
  for (const EccImage& image : images) {
    const auto found = std::ranges::find(next.blocks, image.lba, &WatchedBlock::lba);
    if (found != next.blocks.end()) {
      found->crc = crc64(image.bytes);
    }
  }
  return next;
}

std::vector<std::string> check_disc_state(const StateRecord& base, std::span<const DiscRecord> tail,
                                          const CapturedState& current) {
  TailBounds bounds;
  for (const DiscRecord& record : tail) {
    std::visit(bounds, record);
  }
  std::vector<std::string> mismatches;
  for (const WatchedBlock& expected : base.blocks) {
    check_block(expected, current, bounds, mismatches);
  }
  check_recorded(base, current, mismatches);
  return mismatches;
}

}  // namespace rurifs
