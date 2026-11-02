#include "blurayfs/block/recorded_range_map.hpp"

#include <algorithm>

namespace blurayfs {
namespace {

RecordedTrack recorded_track_of(const TrackInformation& track) noexcept {
  RecordedTrack recorded{.session = track.session,
                         .start = track.track_start,
                         .size = track.track_size,
                         .last_recorded = std::nullopt,
                         .recorded_end = std::nullopt};
  if (track.last_recorded_valid) {
    recorded.last_recorded = track.last_recorded_address;
    recorded.recorded_end =
        ((track.last_recorded_address / kLogicalBlocksPerEccBlock) + 1) * kLogicalBlocksPerEccBlock;
    return recorded;
  }
  if (track.next_writable_valid) {
    recorded.recorded_end = track.next_writable_address;
  }
  return recorded;
}

Lba recorded_limit(const RecordedTrack& track) noexcept {
  const Lba track_end = track.start + track.size;
  if (!track.recorded_end.has_value()) {
    return track_end;
  }
  return std::min(*track.recorded_end, track_end);
}

std::vector<SessionExtent> sessions_of(std::span<const RecordedTrack> tracks,
                                       bool last_session_complete) {
  std::vector<SessionExtent> sessions;
  for (const RecordedTrack& track : tracks) {
    const Lba track_end = track.start + track.size;
    const auto found = std::ranges::find(sessions, track.session, &SessionExtent::number);
    if (found == sessions.end()) {
      sessions.push_back(SessionExtent{
          .number = track.session, .start = track.start, .end = track_end, .closed = true});
      continue;
    }
    found->end = std::max(found->end, track_end);
  }
  std::ranges::sort(sessions, {}, &SessionExtent::number);
  if (!sessions.empty()) {
    sessions.back().closed = last_session_complete;
  }
  return sessions;
}

}  // namespace

RecordedRangeMap::RecordedRangeMap(const MediaInfo& media) noexcept : media_(media) {}

Result<void> RecordedRangeMap::refresh(DeviceSession& session) {
  if (!may_have_unrecorded_area(media_)) {
    // 全域が記録済みである。トラック情報を読む必要がない。
    recorded_end_ = media_.total_blocks;
    return {};
  }
  return refresh_tracks(session);
}

Result<void> RecordedRangeMap::refresh_tracks(DeviceSession& session) {
  Result<DiscInformation> disc = session.read_disc_information();
  const DiscInformation* disc_value = disc.value_or_null();
  if (disc_value == nullptr) {
    return *disc.error_if_failed();
  }

  std::vector<RecordedTrack> tracks;
  // 16 ビットの変数では last_track が 65535 のとき一周して終わらない。
  for (std::uint32_t number = 1; number <= disc_value->last_track; ++number) {
    Result<TrackInformation> track =
        session.read_track_information(static_cast<std::uint16_t>(number));
    const TrackInformation* track_value = track.value_or_null();
    if (track_value == nullptr) {
      return *track.error_if_failed();
    }
    tracks.push_back(recorded_track_of(*track_value));
  }
  std::ranges::sort(tracks, {}, &RecordedTrack::start);
  tracks_ = std::move(tracks);
  sessions_ = sessions_of(tracks_, disc_value->last_session_complete);
  if (tracks_.empty()) {
    // トラックを答えないドライブでは終端を決められない。未知のままにする。
    return {};
  }
  last_recorded_ = tracks_.back().last_recorded;
  recorded_end_ = tracks_.back().recorded_end;
  return {};
}

bool RecordedRangeMap::is_recorded(Lba lba, std::uint64_t count) const noexcept {
  if (tracks_.empty()) {
    if (!recorded_end_.has_value()) {
      return true;
    }
    return lba + count <= *recorded_end_;
  }
  // トラックは重ならないため、各トラックの記録済みの部分との重なりの合計が
  // 範囲の長さに届けば、範囲全体が記録済みである。
  const Lba end = lba + count;
  std::uint64_t covered = 0;
  for (const RecordedTrack& track : tracks_) {
    const Lba first = std::max(lba, track.start);
    const Lba last = std::min(end, recorded_limit(track));
    if (first < last) {
      covered += last - first;
    }
  }
  return covered == count;
}

std::vector<Chunk> RecordedRangeMap::recorded_parts(const Chunk& chunk) const {
  const Lba end = chunk.start_lba + chunk.block_count;
  if (tracks_.empty()) {
    if (!recorded_end_.has_value()) {
      return {chunk};
    }
    if (chunk.start_lba >= *recorded_end_) {
      return {};
    }
    return {Chunk{.start_lba = chunk.start_lba,
                  .block_count = std::min(end, *recorded_end_) - chunk.start_lba}};
  }
  std::vector<Chunk> parts;
  for (const RecordedTrack& track : tracks_) {
    const Lba first = std::max(chunk.start_lba, track.start);
    const Lba last = std::min(end, recorded_limit(track));
    if (first < last) {
      parts.push_back(Chunk{.start_lba = first, .block_count = last - first});
    }
  }
  return parts;
}

bool RecordedRangeMap::has_session(std::uint16_t number) const noexcept {
  if (sessions_.empty()) {
    // セッションの区切りを持たない媒体は、セッション 1 だけを持つものとして扱う。
    return number == 1;
  }
  return std::ranges::any_of(
      sessions_, [number](const SessionExtent& session) { return session.number == number; });
}

std::optional<Lba> RecordedRangeMap::recorded_end() const noexcept { return recorded_end_; }

std::optional<Lba> RecordedRangeMap::last_recorded_address() const noexcept {
  return last_recorded_;
}

}  // namespace blurayfs
