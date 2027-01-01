#include "rurifs/udf/track_space.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"

namespace rurifs {
namespace {

constexpr std::size_t kMaxOpenTracks = 4;
constexpr std::uint64_t kMinBlocksToSplit = 2;

Error no_space(const char* detail) {
  return Error{
      .code = ErrorCode::kNoSpace, .sense = std::nullopt, .lba = std::nullopt, .detail = detail};
}

std::uint64_t ecc_blocks_of(std::uint64_t blocks) noexcept {
  return blocks / kLogicalBlocksPerEccBlock;
}

template <typename Track>
Result<std::vector<Track>> read_tracks(DeviceSession& session) {
  Result<DiscInformation> disc = session.read_disc_information();
  const DiscInformation* disc_value = disc.value_or_null();
  if (disc_value == nullptr) {
    return *disc.error_if_failed();
  }
  std::vector<Track> tracks;
  for (std::uint32_t number = 1; number <= disc_value->last_track; ++number) {
    Result<TrackInformation> info =
        session.read_track_information(static_cast<std::uint16_t>(number));
    const TrackInformation* value = info.value_or_null();
    if (value == nullptr) {
      return *info.error_if_failed();
    }
    tracks.push_back(Track{.start = value->track_start,
                           .end = value->track_start + value->track_size,
                           .next_writable = value->next_writable_address,
                           .free_blocks = value->next_writable_valid ? value->free_blocks : 0});
  }
  return tracks;
}

template <typename Track>
Result<std::size_t> find_anchor(const std::vector<Track>& tracks, Lba lba) {
  const auto found = std::ranges::find_if(
      tracks, [lba](const Track& track) { return track.start <= lba && lba < track.end; });
  if (found == tracks.end()) {
    return Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = lba,
                 .detail = "metadata position is outside every track"};
  }
  return static_cast<std::size_t>(std::distance(tracks.begin(), found));
}

template <typename Track>
std::size_t count_open(const std::vector<Track>& tracks) {
  return static_cast<std::size_t>(std::ranges::count_if(
      tracks, [](const Track& track) { return ecc_blocks_of(track.free_blocks) > 0; }));
}

}  // namespace

TrackSpace::TrackSpace(std::vector<Track> tracks, std::size_t anchor_index, Lba metadata_lba)
    : tracks_(std::move(tracks)), anchor_index_(anchor_index), metadata_lba_(metadata_lba) {}

Result<TrackSpace> TrackSpace::load(DeviceSession& session, Lba metadata_lba) {
  TrackSpace space({}, 0, metadata_lba);
  const Result<void> loaded = space.refresh(session);
  const Error* failure = loaded.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return space;
}

Result<void> TrackSpace::refresh(DeviceSession& session) {
  Result<std::vector<Track>> read = read_tracks<Track>(session);
  std::vector<Track>* tracks = read.value_or_null();
  if (tracks == nullptr) {
    return *read.error_if_failed();
  }
  const Result<std::size_t> anchor = find_anchor(*tracks, metadata_lba_);
  const std::size_t* anchor_index = anchor.value_or_null();
  if (anchor_index == nullptr) {
    return *anchor.error_if_failed();
  }
  tracks_ = std::move(*tracks);
  anchor_index_ = *anchor_index;
  assign_roles();
  return {};
}

Result<TrackRun> TrackSpace::allocate(DeviceSession& session, TrackRole role,
                                      std::uint32_t ecc_blocks) {
  const std::optional<std::size_t> existing = role_index(role);
  if (existing.has_value()) {
    return take(*existing, ecc_blocks);
  }
  const Result<std::size_t> created =
      role == TrackRole::kData ? split_for_data(session) : split_for_metadata(session);
  const std::size_t* created_index = created.value_or_null();
  if (created_index == nullptr) {
    return *created.error_if_failed();
  }
  return take(*created_index, ecc_blocks);
}

std::uint64_t TrackSpace::free_blocks() const noexcept {
  std::uint64_t total = 0;
  if (roles_.metadata.has_value()) {
    total += tracks_[*roles_.metadata].free_blocks;
  }
  if (roles_.data.has_value()) {
    total += tracks_[*roles_.data].free_blocks;
  }
  return total;
}

std::uint64_t TrackSpace::recorded_blocks() const noexcept {
  std::uint64_t total = 0;
  for (const Track& track : tracks_) {
    total += (track.end - track.start) - track.free_blocks;
  }
  return total;
}

Result<std::size_t> TrackSpace::split_for_data(DeviceSession& session) {
  const std::optional<std::size_t> metadata = roles_.metadata;
  if (!metadata.has_value()) {
    return no_space("no metadata track to split");
  }
  const std::uint64_t ecc_blocks = ecc_blocks_of(tracks_[*metadata].free_blocks);
  if (ecc_blocks < kMinBlocksToSplit) {
    return no_space("metadata track is too small to split");
  }
  if (count_open(tracks_) >= kMaxOpenTracks) {
    return no_space("too many open tracks");
  }
  return reserve_front(session, *metadata, ecc_blocks - (ecc_blocks / 2));
}

Result<std::size_t> TrackSpace::split_for_metadata(DeviceSession& session) {
  const std::optional<std::size_t> data = roles_.data;
  if (!data.has_value()) {
    return no_space("no data track to split");
  }
  const std::uint64_t ecc_blocks = ecc_blocks_of(tracks_[*data].free_blocks);
  if (ecc_blocks < kMinBlocksToSplit) {
    return no_space("data track is too small to split");
  }
  if (count_open(tracks_) >= kMaxOpenTracks) {
    return no_space("too many open tracks");
  }
  std::size_t unrecorded = *data;
  if (tracks_[unrecorded].next_writable > tracks_[unrecorded].start) {
    const Result<std::size_t> rest = reserve_front(session, unrecorded, 0);
    const std::size_t* rest_index = rest.value_or_null();
    if (rest_index == nullptr) {
      return *rest.error_if_failed();
    }
    unrecorded = *rest_index;
  }
  const Result<std::size_t> back = reserve_front(session, unrecorded, ecc_blocks / 2);
  const Error* failure = back.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  anchor_index_ = unrecorded;
  metadata_lba_ = tracks_[unrecorded].start;
  assign_roles();
  return unrecorded;
}

Result<std::size_t> TrackSpace::reserve_front(DeviceSession& session, std::size_t index,
                                              std::uint64_t front_ecc_blocks) {
  const Track original = tracks_[index];
  const Lba split = original.next_writable + (front_ecc_blocks * kLogicalBlocksPerEccBlock);
  const Result<void> reserved = session.reserve_track(split);
  const Error* failure = reserved.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  const std::uint64_t front_blocks = split - original.next_writable;
  tracks_[index].end = split;
  tracks_[index].free_blocks = front_blocks;
  tracks_.insert(std::next(tracks_.begin(), static_cast<std::ptrdiff_t>(index + 1)),
                 Track{.start = split,
                       .end = original.end,
                       .next_writable = split,
                       .free_blocks = original.free_blocks - front_blocks});
  assign_roles();
  return index + 1;
}

TrackRun TrackSpace::take(std::size_t index, std::uint32_t ecc_blocks) {
  Track& track = tracks_[index];
  const std::uint64_t available = ecc_blocks_of(track.free_blocks);
  const auto granted = static_cast<std::uint32_t>(std::min<std::uint64_t>(available, ecc_blocks));
  const TrackRun run{.lba = track.next_writable, .ecc_blocks = granted};
  const std::uint64_t blocks = static_cast<std::uint64_t>(granted) * kLogicalBlocksPerEccBlock;
  track.next_writable += blocks;
  track.free_blocks -= blocks;
  assign_roles();
  return run;
}

bool TrackSpace::has_role(TrackRole role) const noexcept { return role_index(role).has_value(); }

Result<bool> TrackSpace::confirm(DeviceSession& session, TrackRole role) {
  const std::optional<std::size_t> index = role_index(role);
  if (!index.has_value()) {
    return false;
  }
  Result<TrackInformation> info =
      session.read_track_information(static_cast<std::uint16_t>(*index + 1));
  const TrackInformation* value = info.value_or_null();
  if (value == nullptr) {
    return *info.error_if_failed();
  }
  Track& track = tracks_[*index];
  const bool has_moved =
      !value->next_writable_valid || value->next_writable_address > track.next_writable;
  if (!has_moved) {
    return false;
  }
  track.next_writable = value->next_writable_address;
  track.free_blocks = value->next_writable_valid ? value->free_blocks : 0;
  assign_roles();
  return true;
}

std::optional<std::size_t> TrackSpace::role_index(TrackRole role) const noexcept {
  return role == TrackRole::kMetadata ? roles_.metadata : roles_.data;
}

void TrackSpace::assign_roles() noexcept {
  std::optional<std::size_t> first;
  std::optional<std::size_t> last;
  for (std::size_t index = anchor_index_ + 1; index < tracks_.size(); ++index) {
    if (ecc_blocks_of(tracks_[index].free_blocks) > 0) {
      if (!first.has_value()) {
        first = index;
      }
      last = index;
    }
  }
  roles_ = Roles{};
  if (ecc_blocks_of(tracks_[anchor_index_].free_blocks) > 0) {
    roles_.metadata = anchor_index_;
  } else if (first != last) {
    roles_.metadata = first;
  }
  roles_.data = last;
}

}  // namespace rurifs
