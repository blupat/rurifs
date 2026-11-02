#ifndef BLURAYFS_DEVICE_IMAGE_OPTICAL_DEVICE_HPP
#define BLURAYFS_DEVICE_IMAGE_OPTICAL_DEVICE_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/device/optical_device.hpp"

namespace blurayfs {

[[nodiscard]] Result<std::vector<std::byte>> load_image_file(const std::filesystem::path& path);

struct InjectionRule {
  std::optional<std::uint8_t> opcode;
  std::optional<Lba> lba;
  std::uint32_t skip_count = 0;
  std::uint32_t fire_count = 1;
  SenseData sense;

  [[nodiscard]] bool matches(std::uint8_t command_opcode,
                             std::optional<Lba> read_lba) const noexcept;
};

struct TrackProfile {
  std::uint16_t session = 1;
  Lba start = 0;
  std::uint64_t size = 0;
  Lba next_writable_address = 0;
  Lba last_recorded_address = 0;
  bool next_writable_valid = false;
  bool last_recorded_valid = false;
  std::uint64_t free_blocks = 0;
};

struct MediaProfile {
  enum class UnrecordedRead : std::uint8_t {
    kBlankCheck,
    kZeros,
  };

  std::uint16_t current_profile = 0x0043;
  std::uint8_t disc_status = 2;
  std::uint16_t last_track = 1;
  Lba track_start = 0;
  std::uint64_t track_size = 0;
  Lba next_writable_address = 0;
  Lba last_recorded_address = 0;
  bool next_writable_valid = false;
  bool last_recorded_valid = false;

  std::optional<Lba> unrecorded_start;

  UnrecordedRead unrecorded_read = UnrecordedRead::kBlankCheck;

  std::optional<bool> pow_feature = std::nullopt;

  std::vector<TrackProfile> tracks;

  std::uint8_t last_session_state = 3;

  std::optional<std::uint64_t> capacity_blocks = std::nullopt;

  std::optional<bool> removable_medium_load = std::nullopt;
};

class ImageOpticalDevice final : public OpticalDevice {
 public:
  struct Config {
    std::uint32_t max_transfer_blocks = 128;

    MediaProfile media;
  };

  explicit ImageOpticalDevice(std::vector<std::byte> image);
  ImageOpticalDevice(std::vector<std::byte> image, Config config);

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override;

  [[nodiscard]] DeviceCapabilities capabilities() const override;

  void add_injection_rule(InjectionRule rule);

  void inject_read_error(Lba lba, SenseData sense);

 private:
  struct InjectionState {
    InjectionRule rule;
    std::uint32_t seen = 0;

    [[nodiscard]] bool should_fire() noexcept;
  };

  [[nodiscard]] std::optional<SenseData> take_matching_injection(
      std::uint8_t opcode, std::optional<Lba> read_lba) noexcept;

  [[nodiscard]] CommandOutcome dispatch(std::uint8_t opcode, std::span<const std::byte> cdb,
                                        DataBuffer& data) const;
  [[nodiscard]] CommandOutcome execute_read_capacity(DataBuffer& data) const;
  [[nodiscard]] CommandOutcome execute_read10(std::span<const std::byte> cdb,
                                              DataBuffer& data) const;
  [[nodiscard]] CommandOutcome execute_get_configuration(std::span<const std::byte> cdb,
                                                         DataBuffer& data) const;
  [[nodiscard]] CommandOutcome execute_read_disc_information(std::span<const std::byte> cdb,
                                                             DataBuffer& data) const;
  [[nodiscard]] static CommandOutcome execute_start_stop_unit(std::span<const std::byte> cdb);
  [[nodiscard]] static CommandOutcome execute_prevent_allow(std::span<const std::byte> cdb);
  [[nodiscard]] CommandOutcome execute_read_track_information(std::span<const std::byte> cdb,
                                                              DataBuffer& data) const;

  [[nodiscard]] std::optional<Lba> unrecorded_within(Lba lba,
                                                     std::uint16_t block_count) const noexcept;

  [[nodiscard]] std::uint64_t total_blocks() const noexcept;

  [[nodiscard]] TrackProfile track_profile(std::uint32_t track) const noexcept;

  std::vector<std::byte> image_;
  Config config_;
  std::vector<InjectionState> rules_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_DEVICE_IMAGE_OPTICAL_DEVICE_HPP
