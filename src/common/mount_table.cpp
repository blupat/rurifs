#include "rurifs/common/mount_table.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <fstream>
#include <ranges>
#include <sstream>
#include <system_error>
#include <utility>

namespace rurifs {

namespace {

constexpr std::size_t kOctalDigits = 3;
constexpr std::string_view kUserIdKey = "user_id=";

std::string decoded_path(std::string_view text) {
  std::string decoded;
  while (!text.empty()) {
    const std::string_view digits = text.substr(1, kOctalDigits);
    unsigned int value = 0;
    const std::from_chars_result parsed =
        std::from_chars(digits.begin(), digits.end(), value, /*base=*/8);
    if (text.front() == '\\' && parsed.ptr == digits.begin() + kOctalDigits) {
      decoded.push_back(static_cast<char>(value));
      text.remove_prefix(1 + kOctalDigits);
    } else {
      decoded.push_back(text.front());
      text.remove_prefix(1);
    }
  }
  return decoded;
}

std::optional<std::uint32_t> user_id_of(const std::string& options) {
  std::istringstream stream(options);
  std::string option;
  while (std::getline(stream, option, ',')) {
    if (!option.starts_with(kUserIdKey)) {
      continue;
    }
    const std::string_view text = std::string_view{option}.substr(kUserIdKey.size());
    std::uint32_t value = 0;
    if (std::from_chars(text.begin(), text.end(), value).ec == std::errc{}) {
      return value;
    }
  }
  return std::nullopt;
}

std::optional<MountEntry> entry_of(const std::string& line) {
  std::istringstream stream(line);
  std::string skipped;
  MountEntry entry;
  std::string mountpoint;
  stream >> skipped >> skipped >> skipped >> skipped >> mountpoint >> skipped;
  while (skipped != "-" && stream >> skipped) {
  }
  std::string options;
  if (!(stream >> skipped >> entry.source >> options)) {
    return std::nullopt;
  }
  entry.mountpoint = decoded_path(mountpoint);
  entry.user_id = user_id_of(options);
  return entry;
}

}  // namespace

std::vector<MountEntry> parse_mount_table(std::istream& table) {
  std::vector<MountEntry> mounts;
  std::string line;
  while (std::getline(table, line)) {
    std::optional<MountEntry> entry = entry_of(line);
    if (entry.has_value()) {
      mounts.push_back(std::move(*entry));
    }
  }
  return mounts;
}

std::vector<MountEntry> read_mount_table() {
  std::ifstream table("/proc/self/mountinfo");
  return parse_mount_table(table);
}

const MountEntry* mount_at(std::span<const MountEntry> mounts,
                           std::string_view mountpoint) noexcept {
  const auto last_first = std::views::reverse(mounts);
  const auto found = std::ranges::find(last_first, mountpoint, &MountEntry::mountpoint);
  return found == last_first.end() ? nullptr : &*found;
}

}  // namespace rurifs
