#include "rurifs/virtual_disc/media_state_file.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/types.hpp"

namespace rurifs {
namespace {

constexpr std::string_view kHeaderKey = "rurifs-media-state";
constexpr std::string_view kVersion = "1";
constexpr std::string_view kTrackKey = "track";
constexpr std::string_view kNoValue = "-";
constexpr std::string_view kBlankCheckText = "blank-check";
constexpr std::string_view kZerosText = "zeros";
constexpr std::string_view kSpaces = " \t\r";
constexpr std::size_t kTrackFieldCount = 8;

struct Line {
  std::size_t number = 0;
  std::string_view key;
  std::string_view value;
};

std::vector<std::string_view> split_words(std::string_view text) {
  std::vector<std::string_view> words;
  std::size_t position = text.find_first_not_of(kSpaces);
  while (position != std::string_view::npos) {
    const std::size_t end = text.find_first_of(kSpaces, position);
    words.push_back(text.substr(position, end - position));
    position = text.find_first_not_of(kSpaces, end);
  }
  return words;
}

std::vector<Line> collect_lines(std::string_view text) {
  std::vector<Line> lines;
  std::size_t number = 0;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t end = std::min(text.find('\n', start), text.size());
    const std::string_view line = text.substr(start, end - start);
    ++number;
    start = end + 1;
    const std::size_t key_start = line.find_first_not_of(kSpaces);
    if (key_start == std::string_view::npos || line[key_start] == '#') {
      continue;
    }
    const std::size_t key_end = std::min(line.find_first_of(kSpaces, key_start), line.size());
    const std::size_t value_start = std::min(line.find_first_not_of(kSpaces, key_end), line.size());
    const std::size_t value_end = line.find_last_not_of(kSpaces) + 1;
    lines.push_back(Line{.number = number,
                         .key = line.substr(key_start, key_end - key_start),
                         .value = line.substr(value_start, value_end - value_start)});
  }
  return lines;
}

template <typename T>
std::optional<T> parse_unsigned(std::string_view text) {
  T value{};
  const char* const begin = text.data();
  const char* const end = text.data() + text.size();
  const std::from_chars_result parsed = std::from_chars(begin, end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end) {
    return std::nullopt;
  }
  return value;
}

std::optional<bool> parse_flag(std::string_view text) {
  if (text == "1") {
    return true;
  }
  if (text == "0") {
    return false;
  }
  return std::nullopt;
}

std::optional<MediaProfile::UnrecordedRead> parse_unrecorded_read(std::string_view text) {
  if (text == kBlankCheckText) {
    return MediaProfile::UnrecordedRead::kBlankCheck;
  }
  if (text == kZerosText) {
    return MediaProfile::UnrecordedRead::kZeros;
  }
  return std::nullopt;
}

std::optional<TrackProfile> parse_track(std::string_view text) {
  const std::vector<std::string_view> words = split_words(text);
  if (words.size() != kTrackFieldCount) {
    return std::nullopt;
  }
  std::array<std::uint64_t, kTrackFieldCount> values{};
  for (std::size_t index = 0; index < kTrackFieldCount; ++index) {
    const std::optional<std::uint64_t> value = parse_unsigned<std::uint64_t>(words[index]);
    if (!value.has_value()) {
      return std::nullopt;
    }
    values.at(index) = *value;
  }
  // 数として読めた後で、欄の型と真偽値に入るかを確かめる。
  const std::optional<std::uint16_t> session = parse_unsigned<std::uint16_t>(words[0]);
  const std::optional<bool> next_writable_valid = parse_flag(words[5]);
  const std::optional<bool> last_recorded_valid = parse_flag(words[6]);
  if (!session.has_value() || !next_writable_valid.has_value() ||
      !last_recorded_valid.has_value()) {
    return std::nullopt;
  }
  return TrackProfile{.session = *session,
                      .start = values[1],
                      .size = values[2],
                      .next_writable_address = values[3],
                      .last_recorded_address = values[4],
                      .next_writable_valid = *next_writable_valid,
                      .last_recorded_valid = *last_recorded_valid,
                      .free_blocks = values[7]};
}

class FieldReader {
 public:
  explicit FieldReader(std::string_view text) : lines_(collect_lines(text)) {}

  void read_header() {
    const std::optional<std::string_view> value = take(kHeaderKey);
    if (value.has_value() && *value != kVersion) {
      fail("unsupported version: " + std::string{*value});
    }
  }

  template <typename T>
  void read(std::string_view key, T& out) {
    const std::optional<std::string_view> value = take(key);
    if (!value.has_value()) {
      return;
    }
    const std::optional<T> parsed = parse_unsigned<T>(*value);
    if (!parsed.has_value()) {
      fail("invalid number for " + std::string{key});
      return;
    }
    out = *parsed;
  }

  void read(std::string_view key, bool& out) {
    const std::optional<std::string_view> value = take(key);
    if (!value.has_value()) {
      return;
    }
    const std::optional<bool> parsed = parse_flag(*value);
    if (!parsed.has_value()) {
      fail("invalid flag for " + std::string{key});
      return;
    }
    out = *parsed;
  }

  void read(std::string_view key, std::optional<std::uint64_t>& out) {
    const std::optional<std::string_view> value = take(key);
    if (!value.has_value() || *value == kNoValue) {
      return;
    }
    const std::optional<std::uint64_t> parsed = parse_unsigned<std::uint64_t>(*value);
    if (!parsed.has_value()) {
      fail("invalid number for " + std::string{key});
      return;
    }
    out = parsed;
  }

  void read(std::string_view key, std::optional<bool>& out) {
    const std::optional<std::string_view> value = take(key);
    if (!value.has_value() || *value == kNoValue) {
      return;
    }
    const std::optional<bool> parsed = parse_flag(*value);
    if (!parsed.has_value()) {
      fail("invalid flag for " + std::string{key});
      return;
    }
    out = parsed;
  }

  void read(std::string_view key, MediaProfile::UnrecordedRead& out) {
    const std::optional<std::string_view> value = take(key);
    if (!value.has_value()) {
      return;
    }
    const std::optional<MediaProfile::UnrecordedRead> parsed = parse_unrecorded_read(*value);
    if (!parsed.has_value()) {
      fail("invalid value for " + std::string{key});
      return;
    }
    out = *parsed;
  }

  void read_tracks(std::vector<TrackProfile>& out) {
    while (failure_ == std::nullopt && next_ < lines_.size()) {
      const std::optional<std::string_view> value = take(kTrackKey);
      if (!value.has_value()) {
        return;
      }
      const std::optional<TrackProfile> track = parse_track(*value);
      if (!track.has_value()) {
        fail("invalid track");
        return;
      }
      out.push_back(*track);
    }
  }

  [[nodiscard]] const std::optional<std::string>& failure() const noexcept { return failure_; }

 private:
  std::optional<std::string_view> take(std::string_view key) {
    if (failure_.has_value()) {
      return std::nullopt;
    }
    if (next_ >= lines_.size()) {
      fail("missing " + std::string{key});
      return std::nullopt;
    }
    const Line& line = lines_[next_];
    ++next_;
    if (line.key != key) {
      fail("expected " + std::string{key} + " but found " + std::string{line.key});
      return std::nullopt;
    }
    return line.value;
  }

  void fail(std::string message) {
    const std::size_t number = next_ == 0 ? 0 : lines_[next_ - 1].number;
    failure_ = "line " + std::to_string(number) + ": " + std::move(message);
  }

  std::vector<Line> lines_;
  std::size_t next_ = 0;
  std::optional<std::string> failure_;
};

void append_field(std::string& out, std::string_view key, std::string_view value) {
  out += key;
  out += ' ';
  out += value;
  out += '\n';
}

std::string_view flag_text(bool value) { return value ? "1" : "0"; }

std::string optional_text(const std::optional<std::uint64_t>& value) {
  return value.has_value() ? std::to_string(*value) : std::string{kNoValue};
}

std::string optional_text(const std::optional<bool>& value) {
  return value.has_value() ? std::string{flag_text(*value)} : std::string{kNoValue};
}

std::string_view unrecorded_read_text(MediaProfile::UnrecordedRead value) {
  return value == MediaProfile::UnrecordedRead::kZeros ? kZerosText : kBlankCheckText;
}

std::string track_text(const TrackProfile& track) {
  std::string text = std::to_string(track.session);
  text += ' ' + std::to_string(track.start);
  text += ' ' + std::to_string(track.size);
  text += ' ' + std::to_string(track.next_writable_address);
  text += ' ' + std::to_string(track.last_recorded_address);
  text += ' ';
  text += flag_text(track.next_writable_valid);
  text += ' ';
  text += flag_text(track.last_recorded_valid);
  text += ' ' + std::to_string(track.free_blocks);
  return text;
}

}  // namespace

std::filesystem::path media_state_path(const std::filesystem::path& image) {
  std::filesystem::path state = image;
  state += ".media";
  return state;
}

std::string format_media_state(const MediaProfile& media) {
  std::string out;
  append_field(out, kHeaderKey, kVersion);
  append_field(out, "current_profile", std::to_string(media.current_profile));
  append_field(out, "disc_status", std::to_string(media.disc_status));
  append_field(out, "last_track", std::to_string(media.last_track));
  append_field(out, "track_start", std::to_string(media.track_start));
  append_field(out, "track_size", std::to_string(media.track_size));
  append_field(out, "next_writable_address", std::to_string(media.next_writable_address));
  append_field(out, "last_recorded_address", std::to_string(media.last_recorded_address));
  append_field(out, "next_writable_valid", flag_text(media.next_writable_valid));
  append_field(out, "last_recorded_valid", flag_text(media.last_recorded_valid));
  append_field(out, "unrecorded_start", optional_text(media.unrecorded_start));
  append_field(out, "unrecorded_read", unrecorded_read_text(media.unrecorded_read));
  append_field(out, "unrecorded_from_tracks", flag_text(media.unrecorded_from_tracks));
  append_field(out, "pow_feature", optional_text(media.pow_feature));
  append_field(out, "last_session_state", std::to_string(media.last_session_state));
  append_field(out, "capacity_blocks", optional_text(media.capacity_blocks));
  append_field(out, "removable_medium_load", optional_text(media.removable_medium_load));
  for (const TrackProfile& track : media.tracks) {
    append_field(out, kTrackKey, track_text(track));
  }
  return out;
}

Result<MediaProfile> parse_media_state(std::string_view text) {
  MediaProfile media;
  FieldReader reader(text);
  reader.read_header();
  reader.read("current_profile", media.current_profile);
  reader.read("disc_status", media.disc_status);
  reader.read("last_track", media.last_track);
  reader.read("track_start", media.track_start);
  reader.read("track_size", media.track_size);
  reader.read("next_writable_address", media.next_writable_address);
  reader.read("last_recorded_address", media.last_recorded_address);
  reader.read("next_writable_valid", media.next_writable_valid);
  reader.read("last_recorded_valid", media.last_recorded_valid);
  reader.read("unrecorded_start", media.unrecorded_start);
  reader.read("unrecorded_read", media.unrecorded_read);
  reader.read("unrecorded_from_tracks", media.unrecorded_from_tracks);
  reader.read("pow_feature", media.pow_feature);
  reader.read("last_session_state", media.last_session_state);
  reader.read("capacity_blocks", media.capacity_blocks);
  reader.read("removable_medium_load", media.removable_medium_load);
  reader.read_tracks(media.tracks);
  const std::optional<std::string>& failure = reader.failure();
  if (failure.has_value()) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "invalid media state: " + *failure};
  }
  return media;
}

}  // namespace rurifs
