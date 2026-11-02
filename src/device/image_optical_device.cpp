#include "blurayfs/device/image_optical_device.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <ios>
#include <system_error>
#include <utility>

#include "blurayfs/device/media_info.hpp"
#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

std::optional<std::size_t> transfer_length(std::span<const std::byte> cdb, const DataBuffer& data,
                                           std::size_t response_size) noexcept {
  if (cdb.size() < kGetConfigurationCdbSize) {
    return std::nullopt;
  }
  const std::size_t length = std::min<std::size_t>(scsi_be16(cdb, 7), response_size);
  if (data.buffer.size() < length) {
    return std::nullopt;
  }
  return length;
}

CommandOutcome make_good(std::size_t transferred) {
  return CommandOutcome{
      .status = kScsiStatusGood, .sense = std::nullopt, .transferred = transferred};
}

void put_feature_descriptor(std::span<std::byte> response, std::uint16_t feature, bool current,
                            std::uint8_t flags) {
  scsi_put_be16(response, kConfigurationHeaderSize, feature);
  response[kConfigurationHeaderSize + 2] = current ? std::byte{0x01} : std::byte{0x00};
  response[kConfigurationHeaderSize + 3] = std::byte{4};
  response[kConfigurationHeaderSize + 4] = std::byte{flags};
}

CommandOutcome make_check_condition(SenseData sense) {
  return CommandOutcome{.status = kScsiStatusCheckCondition, .sense = sense, .transferred = 0};
}

CommandOutcome make_illegal_request(std::uint8_t asc) {
  return make_check_condition(
      SenseData{.sense_key = kSenseKeyIllegalRequest, .asc = asc, .ascq = 0});
}

std::optional<Lba> read10_lba(std::span<const std::byte> cdb) noexcept {
  if (cdb.size() < kRead10CdbSize) {
    return std::nullopt;
  }
  if (std::to_integer<std::uint8_t>(cdb[0]) != kOpcodeRead10) {
    return std::nullopt;
  }
  return static_cast<Lba>(scsi_be32(cdb, 2));
}

std::vector<std::byte> read_all(std::ifstream& stream, std::size_t size) {
  std::vector<char> raw(size);
  stream.read(raw.data(), static_cast<std::streamsize>(size));
  raw.resize(static_cast<std::size_t>(stream.gcount()));

  std::vector<std::byte> image(raw.size());
  std::ranges::transform(raw, image.begin(), [](char value) {
    return static_cast<std::byte>(static_cast<unsigned char>(value));
  });
  return image;
}

}  // namespace

Result<std::vector<std::byte>> load_image_file(const std::filesystem::path& path) {
  std::error_code code;
  if (!std::filesystem::exists(path, code)) {
    return Error{.code = ErrorCode::kDeviceNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "image file does not exist: " + path.string()};
  }
  if (!std::filesystem::is_regular_file(path, code)) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "image path is not a regular file: " + path.string()};
  }

  std::ifstream stream(path, std::ios::binary);
  if (!stream.is_open()) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "cannot open image file: " + path.string()};
  }

  const auto size = static_cast<std::size_t>(std::filesystem::file_size(path, code));
  return read_all(stream, size);
}

bool InjectionRule::matches(std::uint8_t command_opcode,
                            std::optional<Lba> read_lba) const noexcept {
  if (opcode.has_value()) {
    if (*opcode != command_opcode) {
      return false;
    }
  }
  if (!lba.has_value()) {
    return true;
  }
  if (!read_lba.has_value()) {
    return false;
  }
  return *lba == *read_lba;
}

bool ImageOpticalDevice::InjectionState::should_fire() noexcept {
  const std::uint32_t observed = seen;
  ++seen;

  if (observed < rule.skip_count) {
    return false;
  }
  if (rule.fire_count == 0) {
    return true;
  }
  return (observed - rule.skip_count) < rule.fire_count;
}

ImageOpticalDevice::ImageOpticalDevice(std::vector<std::byte> image)
    : ImageOpticalDevice(std::move(image), Config{}) {}

ImageOpticalDevice::ImageOpticalDevice(std::vector<std::byte> image, Config config)
    : image_(std::move(image)), config_(std::move(config)) {}

void ImageOpticalDevice::add_injection_rule(InjectionRule rule) {
  rules_.push_back(InjectionState{.rule = rule, .seen = 0});
}

void ImageOpticalDevice::inject_read_error(Lba lba, SenseData sense) {
  add_injection_rule(InjectionRule{
      .opcode = kOpcodeRead10, .lba = lba, .skip_count = 0, .fire_count = 1, .sense = sense});
}

DeviceCapabilities ImageOpticalDevice::capabilities() const {
  return DeviceCapabilities{.max_transfer_blocks = config_.max_transfer_blocks};
}

TrackProfile ImageOpticalDevice::track_profile(std::uint32_t track) const noexcept {
  const MediaProfile& media = config_.media;
  if (media.tracks.empty()) {
    return TrackProfile{.session = 1,
                        .start = media.track_start,
                        .size = media.track_size != 0 ? media.track_size : total_blocks(),
                        .next_writable_address = media.next_writable_address,
                        .last_recorded_address = media.last_recorded_address,
                        .next_writable_valid = media.next_writable_valid,
                        .last_recorded_valid = media.last_recorded_valid};
  }
  if (track == 0 || track > media.tracks.size()) {
    return TrackProfile{};
  }
  return media.tracks[track - 1];
}

std::uint64_t ImageOpticalDevice::total_blocks() const noexcept {
  return image_.size() / kLogicalBlockSize;
}

std::optional<SenseData> ImageOpticalDevice::take_matching_injection(
    std::uint8_t opcode, std::optional<Lba> read_lba) noexcept {
  for (InjectionState& state : rules_) {
    if (!state.rule.matches(opcode, read_lba)) {
      continue;
    }
    if (!state.should_fire()) {
      continue;
    }
    return state.rule.sense;
  }
  return std::nullopt;
}

Result<CommandOutcome> ImageOpticalDevice::execute(std::span<const std::byte> cdb, DataBuffer& data,
                                                   std::chrono::milliseconds /*timeout*/) {
  if (cdb.empty()) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const auto opcode = std::to_integer<std::uint8_t>(cdb[0]);
  const std::optional<SenseData> injected = take_matching_injection(opcode, read10_lba(cdb));
  if (injected.has_value()) {
    return make_check_condition(*injected);
  }

  return dispatch(opcode, cdb, data);
}

CommandOutcome ImageOpticalDevice::dispatch(std::uint8_t opcode, std::span<const std::byte> cdb,
                                            DataBuffer& data) const {
  // 未対応の CDB を黙って成功させない。テストが「まだ実装していないコマンドを
  // 使った」ことに気づける必要がある。
  switch (opcode) {
    case kOpcodeTestUnitReady:
      return make_good(0);
    case kOpcodeStartStopUnit:
      return execute_start_stop_unit(cdb);
    case kOpcodePreventAllowMediumRemoval:
      return execute_prevent_allow(cdb);
    case kOpcodeReadCapacity10:
      return execute_read_capacity(data);
    case kOpcodeRead10:
      return execute_read10(cdb, data);
    case kOpcodeGetConfiguration:
      return execute_get_configuration(cdb, data);
    case kOpcodeReadDiscInformation:
      return execute_read_disc_information(cdb, data);
    case kOpcodeReadTrackInformation:
      return execute_read_track_information(cdb, data);
    default:
      break;
  }
  return make_illegal_request(kAscInvalidCommandOperationCode);
}

CommandOutcome ImageOpticalDevice::execute_read_capacity(DataBuffer& data) const {
  if (total_blocks() == 0) {
    return make_check_condition(
        SenseData{.sense_key = kSenseKeyNotReady, .asc = kAscMediumNotPresent, .ascq = 0});
  }
  if (data.buffer.size() < kReadCapacity10DataSize) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const std::uint64_t capacity = config_.media.capacity_blocks.value_or(total_blocks());
  scsi_put_be32(data.buffer, 0, static_cast<std::uint32_t>(capacity - 1));
  scsi_put_be32(data.buffer, 4, kLogicalBlockSize);
  return make_good(kReadCapacity10DataSize);
}

CommandOutcome ImageOpticalDevice::execute_read10(std::span<const std::byte> cdb,
                                                  DataBuffer& data) const {
  if (cdb.size() < kRead10CdbSize) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const auto lba = static_cast<std::uint64_t>(scsi_be32(cdb, 2));
  const std::uint16_t block_count = scsi_be16(cdb, 7);
  if (block_count == 0) {
    return make_good(0);
  }
  if (lba + block_count > total_blocks()) {
    return make_check_condition(
        SenseData{.sense_key = kSenseKeyIllegalRequest, .asc = kAscLbaOutOfRange, .ascq = 0});
  }

  const std::size_t length = static_cast<std::size_t>(block_count) * kLogicalBlockSize;
  if (data.buffer.size() < length) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const std::optional<Lba> unrecorded = unrecorded_within(lba, block_count);
  if (unrecorded.has_value() &&
      config_.media.unrecorded_read == MediaProfile::UnrecordedRead::kBlankCheck) {
    // 未記録領域に 1 ブロックでも掛かれば、コマンド全体が Blank Check になる。
    return make_check_condition(SenseData{
        .sense_key = kSenseKeyBlankCheck, .asc = kAscNoAdditionalSenseInformation, .ascq = 0});
  }

  const std::size_t offset = static_cast<std::size_t>(lba) * kLogicalBlockSize;
  std::ranges::copy(std::span<const std::byte>{image_}.subspan(offset, length),
                    data.buffer.begin());
  if (unrecorded.has_value()) {
    const std::size_t recorded_bytes =
        static_cast<std::size_t>(*unrecorded > lba ? *unrecorded - lba : 0) * kLogicalBlockSize;
    std::ranges::fill(data.buffer.subspan(recorded_bytes, length - recorded_bytes), std::byte{0});
  }
  return make_good(length);
}

CommandOutcome ImageOpticalDevice::execute_get_configuration(std::span<const std::byte> cdb,
                                                             DataBuffer& data) const {
  constexpr std::size_t kDescriptorSize = 8;
  constexpr std::uint8_t kLoadBit = 0x10;
  const std::optional<std::size_t> length =
      transfer_length(cdb, data, kConfigurationHeaderSize + kDescriptorSize);
  if (!length.has_value()) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const bool single_feature = (std::to_integer<std::uint8_t>(cdb[1]) & 0x03U) == 0x02U;
  const std::uint16_t requested = scsi_be16(cdb, 2);
  const std::optional<bool>& pow = config_.media.pow_feature;
  const std::optional<bool>& load = config_.media.removable_medium_load;
  std::size_t response_size = kConfigurationHeaderSize;
  std::array<std::byte, kConfigurationHeaderSize + kDescriptorSize> response{};
  if (single_feature && requested == kFeatureBdRPseudoOverwrite && pow.has_value()) {
    put_feature_descriptor(response, kFeatureBdRPseudoOverwrite, *pow, 0);
    response_size += kDescriptorSize;
  }
  if (single_feature && requested == kFeatureRemovableMedium && load.has_value()) {
    put_feature_descriptor(response, kFeatureRemovableMedium, true, *load ? kLoadBit : 0);
    response_size += kDescriptorSize;
  }
  scsi_put_be32(response, 0, static_cast<std::uint32_t>(response_size - 4));
  scsi_put_be16(response, 6, config_.media.current_profile);
  const std::size_t sent = std::min(*length, response_size);

  std::ranges::copy(std::span<const std::byte>{response}.first(sent), data.buffer.begin());
  return make_good(sent);
}

CommandOutcome ImageOpticalDevice::execute_start_stop_unit(std::span<const std::byte> cdb) {
  if (cdb.size() < kStartStopUnitCdbSize) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }
  return make_good(0);
}

CommandOutcome ImageOpticalDevice::execute_prevent_allow(std::span<const std::byte> cdb) {
  if (cdb.size() < kPreventAllowCdbSize) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }
  return make_good(0);
}

CommandOutcome ImageOpticalDevice::execute_read_disc_information(std::span<const std::byte> cdb,
                                                                 DataBuffer& data) const {
  const std::optional<std::size_t> length =
      transfer_length(cdb, data, kDiscInformationResponseSize);
  if (!length.has_value()) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const MediaProfile& media = config_.media;
  std::array<std::byte, kDiscInformationResponseSize> response{};
  scsi_put_be16(response, 0, kDiscInformationResponseSize - 2);
  response[2] = static_cast<std::byte>((media.disc_status & 0x03U) |
                                       ((media.last_session_state & 0x03U) << 2U));
  response[3] = std::byte{1};  // 先頭トラック番号
  const std::size_t last_track = media.tracks.empty() ? media.last_track : media.tracks.size();
  response[6] = static_cast<std::byte>(last_track & 0xFFU);
  response[11] = static_cast<std::byte>((last_track >> 8U) & 0xFFU);

  std::ranges::copy(std::span<const std::byte>{response}.first(*length), data.buffer.begin());
  return make_good(*length);
}

CommandOutcome ImageOpticalDevice::execute_read_track_information(std::span<const std::byte> cdb,
                                                                  DataBuffer& data) const {
  const std::optional<std::size_t> length =
      transfer_length(cdb, data, kTrackInformationResponseSize);
  if (!length.has_value()) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const std::uint32_t number = scsi_be32(cdb, 2);
  const TrackProfile track = track_profile(number);

  std::array<std::byte, kTrackInformationResponseSize> response{};
  scsi_put_be16(response, 0, kTrackInformationResponseSize - 2);
  response[2] = static_cast<std::byte>(number & 0xFFU);
  response[3] = static_cast<std::byte>(track.session & 0xFFU);
  response[33] = static_cast<std::byte>((track.session >> 8U) & 0xFFU);
  const auto valid_bits = static_cast<std::uint8_t>((track.next_writable_valid ? 0x01U : 0U) |
                                                    (track.last_recorded_valid ? 0x02U : 0U));
  response[7] = static_cast<std::byte>(valid_bits);
  scsi_put_be32(response, 8, static_cast<std::uint32_t>(track.start));
  scsi_put_be32(response, 12, static_cast<std::uint32_t>(track.next_writable_address));
  scsi_put_be32(response, 16, static_cast<std::uint32_t>(track.free_blocks));
  scsi_put_be32(response, 24, static_cast<std::uint32_t>(track.size));
  scsi_put_be32(response, 28, static_cast<std::uint32_t>(track.last_recorded_address));

  std::ranges::copy(std::span<const std::byte>{response}.first(*length), data.buffer.begin());
  return make_good(*length);
}

std::optional<Lba> ImageOpticalDevice::unrecorded_within(Lba lba,
                                                         std::uint16_t block_count) const noexcept {
  const std::optional<Lba> start = config_.media.unrecorded_start;
  if (!start.has_value()) {
    return std::nullopt;
  }
  if (lba + block_count <= *start) {
    return std::nullopt;
  }
  return start;
}

}  // namespace blurayfs
