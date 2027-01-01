#ifndef RURIFS_COMMON_TYPES_HPP
#define RURIFS_COMMON_TYPES_HPP

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rurifs {

using Lba = std::uint64_t;

using Ino = std::uint64_t;

using PartitionRef = std::uint16_t;

using EccBlockNo = std::uint64_t;

inline constexpr std::uint32_t kLogicalBlockSize = 2048;

inline constexpr std::uint32_t kEccBlockSize = 64 * 1024;

inline constexpr std::uint32_t kLogicalBlocksPerEccBlock = kEccBlockSize / kLogicalBlockSize;

inline constexpr Ino kRootIno = 1;

inline constexpr Ino kSubstituteBit = Ino{1} << 63;

using ByteBuffer = std::vector<std::byte>;

struct LogicalBlockAddress {
  std::uint32_t logical_block_number = 0;
  PartitionRef partition_reference_number = 0;

  friend bool operator==(const LogicalBlockAddress&, const LogicalBlockAddress&) = default;
};

struct PhysicalExtent {
  Lba start_lba = 0;
  std::uint64_t block_count = 0;
};

enum class ExtentKind : std::uint8_t { kRecorded, kNotRecorded, kNotAllocated };

[[nodiscard]] std::string_view to_string(ExtentKind kind) noexcept;

struct FileExtent {
  std::uint64_t file_offset = 0;
  std::uint64_t length = 0;
  LogicalBlockAddress location;
  ExtentKind kind = ExtentKind::kRecorded;
};

constexpr bool is_hole(ExtentKind kind) noexcept { return kind != ExtentKind::kRecorded; }

enum class FileKind : std::uint8_t {
  kDirectory,
  kRegular,
  kBlockDevice,
  kCharDevice,
  kFifo,
  kSocket,
  kSymlink,
  kUnsupported,
};

[[nodiscard]] std::string_view to_string(FileKind kind) noexcept;

inline constexpr std::uint32_t kUnsetOwnerId = 0xFFFFFFFFU;

inline constexpr std::uint32_t kMaxExtentsPerFile = 65536;

using FileTime = std::chrono::sys_time<std::chrono::microseconds>;

struct Timestamps {
  FileTime access;
  FileTime modify;
  FileTime attribute;
  std::optional<FileTime> create;
  bool access_invalid = false;
  bool modify_invalid = false;
  bool attribute_invalid = false;
  bool create_invalid = false;
};

struct EntityId {
  static constexpr std::size_t kIdentifierSize = 23;
  static constexpr std::size_t kSuffixSize = 8;

  std::uint8_t flags = 0;
  std::array<std::uint8_t, kIdentifierSize> identifier{};
  std::array<std::uint8_t, kSuffixSize> suffix{};

  [[nodiscard]] std::string identifier_string() const;
};

struct XattrEntry {
  std::string name;
  std::vector<std::byte> value;
  bool read_only = false;
};

enum class ExtendedAttributeSpace : std::uint8_t {
  kEmbedded,
  kIcb,
};

[[nodiscard]] std::string_view to_string(ExtendedAttributeSpace space) noexcept;

struct RawExtendedAttribute {
  std::uint32_t type = 0;
  std::uint8_t subtype = 0;
  std::uint32_t length = 0;
  ExtendedAttributeSpace space = ExtendedAttributeSpace::kEmbedded;
  std::optional<std::string> identifier;
  std::vector<std::byte> payload;
};

struct ExtendedAttributeSpaces {
  std::vector<std::byte> embedded;
  std::vector<std::byte> icb;
};

// ホスト側ジャーナルの識別鍵 (F-30)
inline constexpr std::size_t kJournalKeyBytes = 16;
using JournalKey = std::array<std::byte, kJournalKeyBytes>;

inline constexpr std::size_t kMaxExtendedAttributeBytes = std::size_t{256} * 1024;

struct Timestamp {
  std::uint16_t type_and_timezone = 0;
  std::int16_t year = 0;
  std::uint8_t month = 0;
  std::uint8_t day = 0;
  std::uint8_t hour = 0;
  std::uint8_t minute = 0;
  std::uint8_t second = 0;
  std::uint8_t centiseconds = 0;
  std::uint8_t hundreds_of_microseconds = 0;
  std::uint8_t microseconds = 0;
};

}  // namespace rurifs

// ICB の位置を鍵にする箇所 (`InodeAllocator` のキャッシュ、
// 巡回検出用 visited 集合) が複数あるため、ここに 1 箇所だけ定義する。
template <>
struct std::hash<rurifs::LogicalBlockAddress> {
  std::size_t operator()(const rurifs::LogicalBlockAddress& value) const noexcept {
    const std::size_t block = std::hash<std::uint32_t>{}(value.logical_block_number);
    const std::size_t partition =
        std::hash<rurifs::PartitionRef>{}(value.partition_reference_number);
    // 単純な XOR ではビット位置が重なる衝突が起きやすいため、片方を回転させる。
    return block ^ (partition + 0x9e3779b9U + (block << 6) + (block >> 2));
  }
};

#endif  // RURIFS_COMMON_TYPES_HPP
