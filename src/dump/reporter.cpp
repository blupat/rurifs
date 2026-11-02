#include "blurayfs/dump/reporter.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace blurayfs {

namespace {

[[nodiscard]] char hex_digit(std::uint8_t nibble) noexcept {
  if (nibble < 10) {
    return static_cast<char>('0' + nibble);
  }
  return static_cast<char>('a' + (nibble - 10));
}

void append_padded(std::string& text, std::uint64_t value, std::size_t digits) {
  const std::size_t start = text.size();
  text.append(digits, '0');
  for (std::size_t index = 0; index < digits; ++index) {
    text[start + digits - 1 - index] = static_cast<char>('0' + (value % 10));
    value /= 10;
  }
}

}  // namespace

std::string_view to_string(Section section) noexcept {
  switch (section) {
    case Section::kVrs:
      return "vrs";
    case Section::kAnchor:
      return "anchor";
    case Section::kVds:
      return "vds";
    case Section::kPartition:
      return "partition";
    case Section::kFileSet:
      return "fileset";
    case Section::kTree:
      return "tree";
    case Section::kXattr:
      return "xattr";
    case Section::kSummary:
      return "summary";
  }
  // 列挙にない値を渡された場合。`-Wswitch` を効かせるため default ラベルは書かない。
  return "unknown";
}

std::optional<Section> parse_section(std::string_view name) noexcept {
  // 表を別に持たず `to_string()` を逆に引く。綴りの定義を 1 か所に保つため。
  for (const Section section : kAllSections) {
    if (to_string(section) == name) {
      return section;
    }
  }
  return std::nullopt;
}

bool is_mapped(PartitionMapKind kind) noexcept {
  switch (kind) {
    case PartitionMapKind::kPhysical:
    case PartitionMapKind::kMetadata:
      return true;
    case PartitionMapKind::kSparable:
    case PartitionMapKind::kVirtual:
    case PartitionMapKind::kUnsupported:
      return false;
  }
  return false;
}

std::span<const std::byte> block_bytes(std::span<const std::byte> hexdump,
                                       const AnnotatedBlock& block,
                                       const HexdumpRequest& request) noexcept {
  const std::size_t start =
      std::min<std::size_t>((block.lba - request.lba) * kLogicalBlockSize, hexdump.size());
  return hexdump.subspan(start, std::min<std::size_t>(kLogicalBlockSize, hexdump.size() - start));
}

std::string to_hex(std::span<const std::byte> bytes) {
  std::string text;
  text.reserve(bytes.size() * 2);
  for (const std::byte value : bytes) {
    const auto code = std::to_integer<std::uint8_t>(value);
    text.push_back(hex_digit(static_cast<std::uint8_t>(code >> 4U)));
    text.push_back(hex_digit(static_cast<std::uint8_t>(code & 0x0FU)));
  }
  return text;
}

std::string to_hex(std::uint64_t value, std::size_t digits) {
  std::string text(digits, '0');
  for (std::size_t index = 0; index < digits; ++index) {
    const auto nibble = static_cast<std::uint8_t>((value >> (4U * index)) & 0x0FU);
    text[digits - 1 - index] = hex_digit(nibble);
  }
  return text;
}

std::string to_octal(std::uint32_t value, std::size_t digits) {
  std::string text(digits, '0');
  for (std::size_t index = 0; index < digits; ++index) {
    const auto digit = static_cast<std::uint8_t>((value >> (3U * index)) & 0x07U);
    text[digits - 1 - index] = static_cast<char>('0' + digit);
  }
  return text;
}

std::string format_iso8601(FileTime time) {
  const std::chrono::sys_days days = std::chrono::floor<std::chrono::days>(time);
  const std::chrono::year_month_day date{days};
  const std::chrono::hh_mm_ss clock{std::chrono::floor<std::chrono::seconds>(time - days)};

  constexpr std::size_t kYearDigits = 4;
  std::string text;
  const std::string year = std::to_string(static_cast<int>(date.year()));
  if (year.size() < kYearDigits) {
    text.append(kYearDigits - year.size(), '0');
  }
  text += year;
  text.push_back('-');
  append_padded(text, static_cast<unsigned>(date.month()), 2);
  text.push_back('-');
  append_padded(text, static_cast<unsigned>(date.day()), 2);
  text.push_back('T');
  append_padded(text, static_cast<std::uint64_t>(clock.hours().count()), 2);
  text.push_back(':');
  append_padded(text, static_cast<std::uint64_t>(clock.minutes().count()), 2);
  text.push_back(':');
  append_padded(text, static_cast<std::uint64_t>(clock.seconds().count()), 2);
  text.push_back('Z');
  return text;
}

std::string_view to_string(TargetKind kind) noexcept {
  switch (kind) {
    case TargetKind::kImage:
      return "image";
    case TargetKind::kDevice:
      return "device";
  }
  return "unknown";
}

}  // namespace blurayfs
