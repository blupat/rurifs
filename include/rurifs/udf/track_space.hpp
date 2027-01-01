#ifndef RURIFS_UDF_TRACK_SPACE_HPP
#define RURIFS_UDF_TRACK_SPACE_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"

namespace rurifs {

enum class TrackRole : std::uint8_t { kMetadata, kData };

// 返した書き先。lba から ecc_blocks 個の ECC ブロックが続けて書ける
struct TrackRun {
  Lba lba = 0;
  std::uint32_t ecc_blocks = 0;
};

class TrackSpace {
 public:
  [[nodiscard]] static Result<TrackSpace> load(DeviceSession& session, Lba metadata_lba);
  [[nodiscard]] Result<TrackRun> allocate(DeviceSession& session, TrackRole role,
                                          std::uint32_t ecc_blocks);
  [[nodiscard]] Result<void> refresh(DeviceSession& session);
  [[nodiscard]] std::uint64_t free_blocks() const noexcept;
  [[nodiscard]] std::uint64_t recorded_blocks() const noexcept;
  [[nodiscard]] bool has_role(TrackRole role) const noexcept;
  [[nodiscard]] Result<bool> confirm(DeviceSession& session, TrackRole role);

 private:
  struct Track {
    Lba start = 0;
    Lba end = 0;
    Lba next_writable = 0;
    std::uint64_t free_blocks = 0;
  };

  struct Roles {
    std::optional<std::size_t> metadata;
    std::optional<std::size_t> data;
  };

  TrackSpace(std::vector<Track> tracks, std::size_t anchor_index, Lba metadata_lba);

  [[nodiscard]] Result<std::size_t> split_for_data(DeviceSession& session);
  [[nodiscard]] Result<std::size_t> split_for_metadata(DeviceSession& session);
  [[nodiscard]] Result<std::size_t> reserve_front(DeviceSession& session, std::size_t index,
                                                  std::uint64_t front_ecc_blocks);
  [[nodiscard]] TrackRun take(std::size_t index, std::uint32_t ecc_blocks);
  [[nodiscard]] std::optional<std::size_t> role_index(TrackRole role) const noexcept;
  void assign_roles() noexcept;

  std::vector<Track> tracks_;
  std::size_t anchor_index_;
  Lba metadata_lba_;
  Roles roles_;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_TRACK_SPACE_HPP
