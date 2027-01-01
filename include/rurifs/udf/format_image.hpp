#ifndef RURIFS_UDF_FORMAT_IMAGE_HPP
#define RURIFS_UDF_FORMAT_IMAGE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/disc_layout.hpp"

namespace rurifs {

inline constexpr std::size_t kFormatRandomBytes = 20;

struct FormatRegion {
  Lba start = 0;
  std::vector<std::byte> data;
  bool sync_after = false;
};

struct FormatIdentity {
  Timestamp recording_time;
  std::uint32_t volume_set_time = 0;
  std::array<std::byte, kFormatRandomBytes> random{};
  JournalKey journal_key{};
};

[[nodiscard]] Result<FormatIdentity> make_format_identity(
    const std::filesystem::path& random_source = "/dev/urandom");

[[nodiscard]] std::vector<std::byte> make_volume_set_identifier(
    std::uint32_t time, std::span<const std::byte, kFormatRandomBytes> random);

[[nodiscard]] Result<std::vector<FormatRegion>> build_format_regions(
    const DiscLayout& layout, const FormatIdentity& identity);

}  // namespace rurifs

#endif  // RURIFS_UDF_FORMAT_IMAGE_HPP
