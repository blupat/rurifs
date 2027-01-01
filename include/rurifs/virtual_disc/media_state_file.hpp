#ifndef RURIFS_VIRTUAL_DISC_MEDIA_STATE_FILE_HPP
#define RURIFS_VIRTUAL_DISC_MEDIA_STATE_FILE_HPP

#include <filesystem>
#include <string>
#include <string_view>

#include "rurifs/common/result.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {

[[nodiscard]] std::filesystem::path media_state_path(const std::filesystem::path& image);

[[nodiscard]] std::string format_media_state(const MediaProfile& media);

[[nodiscard]] Result<MediaProfile> parse_media_state(std::string_view text);

}  // namespace rurifs

#endif  // RURIFS_VIRTUAL_DISC_MEDIA_STATE_FILE_HPP
