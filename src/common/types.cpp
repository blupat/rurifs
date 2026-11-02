#include "blurayfs/common/types.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace blurayfs {
namespace {

bool is_padding(std::uint8_t value) noexcept {
  if (value == 0x00) {
    return true;
  }
  return value == 0x20;
}

bool is_printable(std::uint8_t value) noexcept {
  if (value < 0x20) {
    return false;
  }
  return value < 0x7F;
}

std::string to_hex_escape(std::uint8_t value) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string escaped = "\\x";
  escaped.push_back(kDigits[static_cast<std::size_t>(value >> 4U)]);
  escaped.push_back(kDigits[static_cast<std::size_t>(value & 0x0FU)]);
  return escaped;
}

std::size_t significant_length(std::span<const std::uint8_t> bytes) noexcept {
  std::size_t length = bytes.size();
  while (length > 0) {
    if (!is_padding(bytes[length - 1])) {
      return length;
    }
    --length;
  }
  return 0;
}

}  // namespace

std::string_view to_string(ExtentKind kind) noexcept {
  switch (kind) {
    case ExtentKind::kRecorded:
      return "recorded";
    case ExtentKind::kNotRecorded:
      return "not_recorded";
    case ExtentKind::kNotAllocated:
      return "not_allocated";
  }
  // 列挙にない値を渡された場合。`-Wswitch` を効かせるため default ラベルは書かない。
  return "unknown";
}

std::string_view to_string(FileKind kind) noexcept {
  switch (kind) {
    case FileKind::kDirectory:
      return "directory";
    case FileKind::kRegular:
      return "regular";
    case FileKind::kBlockDevice:
      return "block_device";
    case FileKind::kCharDevice:
      return "char_device";
    case FileKind::kFifo:
      return "fifo";
    case FileKind::kSocket:
      return "socket";
    case FileKind::kSymlink:
      return "symlink";
    case FileKind::kUnsupported:
      return "unsupported";
  }
  // 列挙にない値を渡された場合。`-Wswitch` を効かせるため default ラベルは書かない。
  return "unknown";
}

std::string_view to_string(ExtendedAttributeSpace space) noexcept {
  switch (space) {
    case ExtendedAttributeSpace::kEmbedded:
      return "embedded";
    case ExtendedAttributeSpace::kIcb:
      return "icb";
  }
  // 列挙にない値を渡された場合。`-Wswitch` を効かせるため default ラベルは書かない。
  return "unknown";
}

std::string EntityId::identifier_string() const {
  const std::span<const std::uint8_t> bytes(identifier);
  const std::size_t length = significant_length(bytes);

  std::string result;
  for (const std::uint8_t value : bytes.first(length)) {
    if (is_printable(value)) {
      result.push_back(static_cast<char>(value));
      continue;
    }
    result.append(to_hex_escape(value));
  }
  return result;
}

}  // namespace blurayfs
