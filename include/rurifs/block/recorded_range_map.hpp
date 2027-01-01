#ifndef RURIFS_BLOCK_RECORDED_RANGE_MAP_HPP
#define RURIFS_BLOCK_RECORDED_RANGE_MAP_HPP

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "rurifs/block/chunk.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"

namespace rurifs {

struct RecordedTrack {
  std::uint16_t session = 0;
  Lba start = 0;
  std::uint64_t size = 0;
  std::optional<Lba> last_recorded;
  std::optional<Lba> recorded_end;
};

struct SessionExtent {
  std::uint16_t number = 0;
  Lba start = 0;
  Lba end = 0;
  bool closed = false;
};

class RecordedRangeMap {
 public:
  explicit RecordedRangeMap(const MediaInfo& media) noexcept;

  [[nodiscard]] Result<void> refresh(DeviceSession& session);

  [[nodiscard]] bool is_recorded(Lba lba, std::uint64_t count) const noexcept;

  [[nodiscard]] std::vector<Chunk> recorded_parts(const Chunk& chunk) const;

  [[nodiscard]] std::optional<Lba> recorded_end() const noexcept;

  [[nodiscard]] std::optional<Lba> last_recorded_address() const noexcept;

  [[nodiscard]] std::span<const RecordedTrack> tracks() const noexcept { return tracks_; }

  [[nodiscard]] std::span<const SessionExtent> sessions() const noexcept { return sessions_; }

  [[nodiscard]] bool has_session(std::uint16_t number) const noexcept;

 private:
  [[nodiscard]] Result<void> refresh_tracks(DeviceSession& session);

  MediaInfo media_;
  std::optional<Lba> recorded_end_;
  std::optional<Lba> last_recorded_;
  std::vector<RecordedTrack> tracks_;
  std::vector<SessionExtent> sessions_;
};

}  // namespace rurifs

#endif  // RURIFS_BLOCK_RECORDED_RANGE_MAP_HPP
