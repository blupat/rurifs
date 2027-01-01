#ifndef RURIFS_FS_DISC_STATE_HPP
#define RURIFS_FS_DISC_STATE_HPP

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/fs/journal_format.hpp"

namespace rurifs {

// 見張る構造の位置
struct DiscStateSource {
  Lba integrity_lba = 0;
  std::vector<std::pair<Lba, std::uint32_t>> bitmaps;  // BD-RE の Bitmap の先頭の LBA とブロック数
  std::optional<std::uint64_t> recorded_blocks;        // BD-R の記録済みのブロックの数
};

// マウントで読んだ状態と、読めなかった見張る ECC ブロック
struct CapturedState {
  StateRecord state;
  std::vector<Lba> unreadable;
};

[[nodiscard]] std::vector<Lba> watched_ecc_blocks(const DiscStateSource& source);
[[nodiscard]] CapturedState capture_blocks(DeviceSession& session, std::span<const Lba> lbas,
                                           std::optional<std::uint64_t> recorded_blocks);
[[nodiscard]] CapturedState capture_disc_state(DeviceSession& session,
                                               const DiscStateSource& source);
[[nodiscard]] StateRecord with_images(const StateRecord& base, std::span<const EccImage> images);
[[nodiscard]] std::vector<std::string> check_disc_state(const StateRecord& base,
                                                        std::span<const DiscRecord> tail,
                                                        const CapturedState& current);

}  // namespace rurifs

#endif  // RURIFS_FS_DISC_STATE_HPP
