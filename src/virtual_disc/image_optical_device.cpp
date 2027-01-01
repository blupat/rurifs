#include "rurifs/virtual_disc/image_optical_device.hpp"

#include <algorithm>
#include <array>
#include <csignal>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <system_error>
#include <thread>
#include <utility>

#include "rurifs/device/media_info.hpp"
#include "rurifs/device/sense_data.hpp"

namespace rurifs {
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

bool is_streaming(std::span<const std::byte> cdb) noexcept {
  constexpr std::uint8_t kStreamingBit = 0x80;
  return (std::to_integer<std::uint8_t>(cdb[10]) & kStreamingBit) != 0;
}

bool is_vnr(std::span<const std::byte> cdb) noexcept {
  constexpr std::uint8_t kVnrBit = 0x40;
  return !is_streaming(cdb) && (std::to_integer<std::uint8_t>(cdb[10]) & kVnrBit) != 0;
}

CommandOutcome make_check_condition(SenseData sense) {
  return CommandOutcome{.status = kScsiStatusCheckCondition, .sense = sense, .transferred = 0};
}

CommandOutcome make_illegal_request(std::uint8_t asc) {
  return make_check_condition(
      SenseData{.sense_key = kSenseKeyIllegalRequest, .asc = asc, .ascq = 0});
}

CommandOutcome make_not_ready_format_in_progress() {
  return make_check_condition(SenseData{.sense_key = kSenseKeyNotReady,
                                        .asc = kAscLogicalUnitNotReady,
                                        .ascq = kAscqFormatInProgress});
}

void put_fixed_sense(std::span<std::byte> sense, const SenseData& value,
                     std::optional<std::uint16_t> progress) {
  constexpr std::size_t kAdditionalLength = kRequestSenseDataSize - 8;
  constexpr std::byte kSenseKeySpecificValid{0x80};
  sense[0] = std::byte{0x70};
  sense[2] = std::byte{value.sense_key};
  sense[7] = std::byte{kAdditionalLength};
  sense[12] = std::byte{value.asc};
  sense[13] = std::byte{value.ascq};
  if (progress.has_value()) {
    sense[15] = kSenseKeySpecificValid;
    scsi_put_be16(sense, 16, *progress);
  }
}

bool has_supported_format_parameters(std::span<const std::byte> parameters) noexcept {
  constexpr std::byte kImmedBit{0x02};
  constexpr std::uint16_t kFormatDescriptorLength = 8;
  const bool immediate = (parameters[1] & kImmedBit) != std::byte{0};
  const bool descriptor_length = scsi_be16(parameters, 2) == kFormatDescriptorLength;
  const bool full_format = (std::to_integer<std::uint8_t>(parameters[8]) >> 2U) == 0;
  return immediate && descriptor_length && full_format;
}

CommandOutcome make_write_error() {
  return make_check_condition(
      SenseData{.sense_key = kSenseKeyMediumError, .asc = kAscWriteError, .ascq = 0});
}

std::optional<Lba> command_lba(std::span<const std::byte> cdb) noexcept {
  if (cdb.size() < kRead10CdbSize) {
    return std::nullopt;
  }
  const auto opcode = std::to_integer<std::uint8_t>(cdb[0]);
  const bool is_read = opcode == kOpcodeRead10;
  const bool is_write = opcode == kOpcodeWrite12 && cdb.size() >= kWrite12CdbSize;
  if (!is_read && !is_write) {
    return std::nullopt;
  }
  return static_cast<Lba>(scsi_be32(cdb, 2));
}

bool can_split(const TrackProfile& track, Lba lba) noexcept {
  const Lba end = track.start + track.size;
  return lba > track.start && lba < end && lba % kLogicalBlocksPerEccBlock == 0 &&
         end - lba >= kLogicalBlocksPerEccBlock && track.next_writable_valid &&
         lba >= track.next_writable_address;
}

bool track_contains(const TrackProfile& track, Lba lba) noexcept {
  return lba >= track.start && lba < track.start + track.size;
}

Lba round_up_to_ecc_block(Lba lba) noexcept {
  return (lba + kLogicalBlocksPerEccBlock - 1) / kLogicalBlocksPerEccBlock *
         kLogicalBlocksPerEccBlock;
}

bool has_copy_room(const TrackProfile& track, Lba next) noexcept {
  return track.next_writable_valid && next + kLogicalBlocksPerEccBlock <= track.start + track.size;
}

}  // namespace

bool InjectionRule::matches(std::uint8_t command_opcode,
                            std::optional<Lba> command_lba) const noexcept {
  if (opcode.has_value()) {
    if (*opcode != command_opcode) {
      return false;
    }
  }
  if (!lba.has_value()) {
    return true;
  }
  if (!command_lba.has_value()) {
    return false;
  }
  return *lba == *command_lba;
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
    : image_(image.size()), config_(std::move(config)) {
  std::copy_n(image.begin(), std::min(image.size(), image_.size()), image_.bytes().begin());
}

ImageOpticalDevice::ImageOpticalDevice(ImageBuffer image, Config config)
    : image_(std::move(image)), config_(std::move(config)) {}

ImageOpticalDevice::ImageOpticalDevice(std::uint64_t total_blocks, Config config)
    : image_(static_cast<std::size_t>(total_blocks) * kLogicalBlockSize),
      config_(std::move(config)) {}

void ImageOpticalDevice::add_injection_rule(InjectionRule rule) {
  rules_.push_back(InjectionState{.rule = rule, .seen = 0});
}

void ImageOpticalDevice::inject_read_error(Lba lba, SenseData sense) {
  add_injection_rule(InjectionRule{
      .opcode = kOpcodeRead10, .lba = lba, .skip_count = 0, .fire_count = 1, .sense = sense});
}

void ImageOpticalDevice::attach_record_sink(std::unique_ptr<RecordSink> sink) {
  record_sink_ = std::move(sink);
}

std::span<const Lba> ImageOpticalDevice::streamed_writes() const noexcept {
  return streamed_writes_;
}

std::span<const Lba> ImageOpticalDevice::vnr_writes() const noexcept { return vnr_writes_; }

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

std::optional<InjectionRule> ImageOpticalDevice::take_matching_injection(
    std::uint8_t opcode, std::optional<Lba> command_lba) noexcept {
  for (InjectionState& state : rules_) {
    if (!state.rule.matches(opcode, command_lba)) {
      continue;
    }
    if (!state.should_fire()) {
      continue;
    }
    return state.rule;
  }
  return std::nullopt;
}

std::optional<SenseData> ImageOpticalDevice::take_lost_write_report(std::uint8_t opcode) noexcept {
  if (!lost_write_.has_value() || lost_write_->reported_by.value_or(opcode) != opcode) {
    return std::nullopt;
  }
  const SenseData sense = lost_write_->sense;
  lost_write_.reset();
  return sense;
}

Result<CommandOutcome> ImageOpticalDevice::execute(std::span<const std::byte> cdb, DataBuffer& data,
                                                   std::chrono::milliseconds /*timeout*/) {
  if (cdb.empty()) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const auto opcode = std::to_integer<std::uint8_t>(cdb[0]);
  const std::optional<SenseData> reported = take_lost_write_report(opcode);
  if (reported.has_value()) {
    return make_check_condition(*reported);
  }
  const std::optional<InjectionRule> injected = take_matching_injection(opcode, command_lba(cdb));
  if (injected.has_value() && injected->loses_write) {
    lost_write_ = LostWrite{.sense = injected->sense, .reported_by = injected->reported_by};
    return make_good(data.buffer.size());
  }
  if (injected.has_value()) {
    return make_check_condition(injected->sense);
  }

  return dispatch(opcode, cdb, data);
}

CommandOutcome ImageOpticalDevice::dispatch(std::uint8_t opcode, std::span<const std::byte> cdb,
                                            DataBuffer& data) {
  if (formatter_.in_progress() && opcode != kOpcodeRequestSense &&
      opcode != kOpcodeGetConfiguration) {
    return make_not_ready_format_in_progress();
  }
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
    case kOpcodeWrite12:
      return execute_write12(cdb, data);
    case kOpcodeSynchronizeCache:
      return execute_synchronize_cache(cdb);
    case kOpcodeReserveTrack:
      return execute_reserve_track(cdb);
    case kOpcodeFormatUnit:
      return execute_format_unit(cdb, data);
    case kOpcodeRequestSense:
      return execute_request_sense(cdb, data);
    case kOpcodeReadFormatCapacities:
      return execute_read_format_capacities(cdb, data);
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
  if (needs_format()) {
    return make_check_condition(SenseData{.sense_key = kSenseKeyIllegalRequest,
                                          .asc = kAscCannotWriteMedium,
                                          .ascq = kAscqMediumNotFormatted});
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

  const bool touches = touches_unrecorded(lba, block_count);
  if (touches && config_.media.unrecorded_read == MediaProfile::UnrecordedRead::kBlankCheck) {
    // 未記録領域に 1 ブロックでも掛かれば、コマンド全体が Blank Check になる。
    return make_check_condition(SenseData{
        .sense_key = kSenseKeyBlankCheck, .asc = kAscNoAdditionalSenseInformation, .ascq = 0});
  }

  const std::size_t offset = static_cast<std::size_t>(lba) * kLogicalBlockSize;
  std::ranges::copy(image_.bytes().subspan(offset, length), data.buffer.begin());
  if (touches) {
    clear_unrecorded(lba, data.buffer.first(length));
  }
  return make_good(length);
}

CommandOutcome ImageOpticalDevice::execute_get_configuration(std::span<const std::byte> cdb,
                                                             DataBuffer& data) const {
  constexpr std::size_t kDescriptorSize = 8;
  constexpr std::uint8_t kLoadBit = 0x10;
  constexpr std::uint8_t kStreamWritingBit = 0x01;
  constexpr std::uint8_t kSvnrBit = 0x01;
  const std::optional<std::size_t> length =
      transfer_length(cdb, data, kConfigurationHeaderSize + kDescriptorSize);
  if (!length.has_value()) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const bool single_feature = (std::to_integer<std::uint8_t>(cdb[1]) & 0x03U) == 0x02U;
  const std::uint16_t requested = scsi_be16(cdb, 2);
  const std::optional<bool>& pow = config_.media.pow_feature;
  const std::optional<bool>& load = config_.media.removable_medium_load;
  const std::optional<RealTimeStreaming>& streaming = config_.media.real_time_streaming;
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
  if (single_feature && requested == kFeatureBdWrite) {
    put_feature_descriptor(response, kFeatureBdWrite, is_bd_write_current(),
                           config_.media.bd_write_svnr ? kSvnrBit : 0);
    response_size += kDescriptorSize;
  }
  if (single_feature && requested == kFeatureRealTimeStreaming && streaming.has_value()) {
    put_feature_descriptor(response, kFeatureRealTimeStreaming, streaming->current,
                           streaming->stream_writing ? kStreamWritingBit : 0);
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

CommandOutcome ImageOpticalDevice::execute_write12(std::span<const std::byte> cdb,
                                                   const DataBuffer& data) {
  std::this_thread::sleep_for(config_.write_delay);
  if (cdb.size() < kWrite12CdbSize) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }
  if (refuses_streaming(cdb) || refuses_vnr(cdb)) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const auto lba = static_cast<Lba>(scsi_be32(cdb, 2));
  const std::uint32_t block_count = scsi_be32(cdb, 6);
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
  if (!is_sequential() && config_.media.current_profile != kProfileBdRe) {
    return make_check_condition(SenseData{.sense_key = kSenseKeyIllegalRequest,
                                          .asc = kAscCannotWriteMedium,
                                          .ascq = kAscqIncompatibleFormat});
  }
  if (needs_format()) {
    return make_check_condition(SenseData{.sense_key = kSenseKeyIllegalRequest,
                                          .asc = kAscCannotWriteMedium,
                                          .ascq = kAscqMediumNotFormatted});
  }
  std::optional<std::vector<CopyPlacement>> copies;
  if (is_sequential() && !accept_bd_r_write(lba, block_count, copies)) {
    return make_check_condition(SenseData{.sense_key = kSenseKeyIllegalRequest,
                                          .asc = kAscLbaOutOfRange,
                                          .ascq = kAscqInvalidAddressForWrite});
  }

  if (is_streaming(cdb)) {
    streamed_writes_.push_back(lba);
  }
  if (is_vnr(cdb)) {
    vnr_writes_.push_back(lba);
  }
  const std::span<const std::byte> payload = data.buffer.first(length);
  keep_unsynced(lba, block_count);
  if (!record_write(copies, lba, payload)) {
    return make_write_error();
  }
  stop_after_accepted_write();
  return make_good(length);
}

void ImageOpticalDevice::stop_after_accepted_write() {
  ++accepted_writes_;
  if (!config_.kill_after_writes.has_value() || accepted_writes_ < *config_.kill_after_writes) {
    return;
  }
  // プロセスが止まってもドライブは受け取った記録を終えるので、バッファの分も書き戻してから、
  // 後始末をせずに止める（異常終了を模擬する）
  const std::optional<BufferedExtent> remaining = write_buffer_.drain();
  if (remaining.has_value()) {
    static_cast<void>(record(*remaining, {}));
  }
  lose_unsynced();
  static_cast<void>(config_.raise_signal(SIGKILL));
}

void ImageOpticalDevice::set_unsynced_loss(UnsyncedLoss loss) noexcept { unsynced_loss_ = loss; }

void ImageOpticalDevice::keep_unsynced(Lba lba, std::uint32_t block_count) {
  if (unsynced_loss_ == UnsyncedLoss::kNone) {
    return;
  }
  const std::span<const std::byte> image = image_.bytes();
  for (Lba ecc_lba = lba - (lba % kLogicalBlocksPerEccBlock); ecc_lba < lba + block_count;
       ecc_lba += kLogicalBlocksPerEccBlock) {
    const std::span<const std::byte> rest =
        image.subspan(static_cast<std::size_t>(ecc_lba) * kLogicalBlockSize);
    const std::span<const std::byte> before =
        rest.first(std::min<std::size_t>(rest.size(), kEccBlockSize));
    unsynced_.try_emplace(ecc_lba, before.begin(), before.end());
  }
}

void ImageOpticalDevice::lose_unsynced() {
  const Lba lost = unsynced_loss_ == UnsyncedLoss::kOdd ? 1 : 0;
  for (const auto& [ecc_lba, before] : unsynced_) {
    if (ecc_lba / kLogicalBlocksPerEccBlock % 2 == lost) {
      static_cast<void>(overwrite({}, ecc_lba, before));
    }
  }
}

bool ImageOpticalDevice::record_write(const std::optional<std::vector<CopyPlacement>>& copies,
                                      Lba lba, std::span<const std::byte> data) {
  if (copies.has_value()) {
    return overwrite(*copies, lba, data);
  }
  const std::vector<BufferedExtent> extents = write_buffer_.accept(lba, data);
  const std::span<const BufferedExtent> ready{extents};
  for (std::size_t index = 0; index < ready.size(); ++index) {
    if (!record(ready[index], ready.subspan(index + 1))) {
      return false;
    }
  }
  return true;
}

CommandOutcome ImageOpticalDevice::execute_synchronize_cache(std::span<const std::byte> cdb) {
  std::this_thread::sleep_for(config_.write_delay);
  if (cdb.size() < kSynchronizeCacheCdbSize) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }
  const std::optional<BufferedExtent> remaining = write_buffer_.drain();
  if (remaining.has_value()) {
    if (!record(*remaining, {})) {
      return make_write_error();
    }
  }
  unsynced_.clear();
  return make_good(0);
}

std::optional<std::size_t> ImageOpticalDevice::appendable_track(
    Lba lba, std::uint32_t block_count) const noexcept {
  const std::vector<TrackProfile>& tracks = config_.media.tracks;
  for (std::size_t index = 0; index < tracks.size(); ++index) {
    const TrackProfile& track = tracks[index];
    if (!track.next_writable_valid || track.next_writable_address != lba) {
      continue;
    }
    if (lba + block_count > track.start + track.size) {
      return std::nullopt;
    }
    return index;
  }
  return std::nullopt;
}

bool ImageOpticalDevice::accept_bd_r_write(Lba lba, std::uint32_t block_count,
                                           std::optional<std::vector<CopyPlacement>>& copies) {
  const std::optional<std::size_t> track = appendable_track(lba, block_count);
  if (track.has_value()) {
    advance_next_writable(config_.media.tracks[*track], lba + block_count);
    return true;
  }
  copies = copy_positions(lba, block_count);
  return copies.has_value();
}

std::optional<std::vector<ImageOpticalDevice::CopyPlacement>> ImageOpticalDevice::copy_positions(
    Lba lba, std::uint32_t block_count) const {
  if (!config_.media.pow_feature.value_or(false) || touches_unrecorded(lba, block_count)) {
    return std::nullopt;
  }
  const std::vector<TrackProfile>& tracks = config_.media.tracks;
  for (std::size_t index = 0; index < tracks.size(); ++index) {
    if (track_contains(tracks[index], lba)) {
      return place_copies(tracks, index, lba, block_count);
    }
  }
  return std::nullopt;
}

std::optional<std::vector<ImageOpticalDevice::CopyPlacement>> ImageOpticalDevice::place_copies(
    std::span<const TrackProfile> tracks, std::size_t from, Lba lba, std::uint32_t block_count) {
  std::vector<Lba> next(tracks.size());
  for (std::size_t index = 0; index < tracks.size(); ++index) {
    next[index] = round_up_to_ecc_block(tracks[index].next_writable_address);
  }
  const Lba end = round_up_to_ecc_block(lba + block_count);
  Lba source = lba / kLogicalBlocksPerEccBlock * kLogicalBlocksPerEccBlock;
  std::vector<CopyPlacement> copies;
  for (std::size_t step = 0; step < tracks.size(); ++step) {
    const std::size_t index = (from + step) % tracks.size();
    while (source < end && has_copy_room(tracks[index], next[index])) {
      copies.push_back(CopyPlacement{.source = source, .destination = next[index]});
      source += kLogicalBlocksPerEccBlock;
      next[index] += kLogicalBlocksPerEccBlock;
    }
  }
  if (source < end) {
    return std::nullopt;
  }
  return copies;
}

bool ImageOpticalDevice::overwrite(std::span<const CopyPlacement> copies, Lba lba,
                                   std::span<const std::byte> data) {
  const std::optional<BufferedExtent> pending = write_buffer_.drain();
  if (pending.has_value() && !record(*pending, {})) {
    return false;
  }
  const std::span<std::byte> image = image_.bytes();
  std::ranges::copy(data,
                    std::next(image.begin(), static_cast<std::ptrdiff_t>(lba * kLogicalBlockSize)));
  if (record_sink_ != nullptr) {
    const Result<void> written = record_sink_->recorded(lba, data, media_to_record({}));
    if (written.error_if_failed() != nullptr) {
      return false;
    }
  }

  return std::ranges::all_of(
      copies, [this](const CopyPlacement& placement) { return record_copy(placement); });
}

bool ImageOpticalDevice::record_copy(const CopyPlacement& placement) {
  const std::span<const std::byte> cluster = image_.bytes().subspan(
      static_cast<std::size_t>(placement.source) * kLogicalBlockSize,
      static_cast<std::size_t>(kLogicalBlocksPerEccBlock) * kLogicalBlockSize);
  const BufferedExtent copy{.start = placement.destination,
                            .data = std::vector<std::byte>(cluster.begin(), cluster.end())};
  return record(copy, {});
}

bool ImageOpticalDevice::record(const BufferedExtent& extent,
                                std::span<const BufferedExtent> waiting) {
  const auto offset = static_cast<std::ptrdiff_t>(extent.start * kLogicalBlockSize);
  const std::span<std::byte> image = image_.bytes();
  std::ranges::copy(extent.data, std::next(image.begin(), offset));
  Lba end = extent.start + (extent.data.size() / kLogicalBlockSize);

  if (is_sequential()) {
    const Lba padded = std::min<Lba>(round_up_to_ecc_block(end), total_blocks());
    std::fill(std::next(image.begin(), static_cast<std::ptrdiff_t>(end * kLogicalBlockSize)),
              std::next(image.begin(), static_cast<std::ptrdiff_t>(padded * kLogicalBlockSize)),
              std::byte{0});
    end = padded;
    for (TrackProfile& track : config_.media.tracks) {
      if (!track_contains(track, extent.start)) {
        continue;
      }
      track.last_recorded_address = end - 1;
      track.last_recorded_valid = true;
      advance_next_writable(track, end);
    }
  }

  std::optional<Lba>& unrecorded = config_.media.unrecorded_start;
  if (unrecorded.has_value() && *unrecorded >= extent.start) {
    unrecorded = std::max(*unrecorded, end);
  }

  if (record_sink_ == nullptr) {
    return true;
  }
  const std::span<const std::byte> recorded =
      image_.bytes().subspan(static_cast<std::size_t>(extent.start) * kLogicalBlockSize,
                             static_cast<std::size_t>(end - extent.start) * kLogicalBlockSize);
  const Result<void> written =
      record_sink_->recorded(extent.start, recorded, media_to_record(waiting));
  return written.error_if_failed() == nullptr;
}

void ImageOpticalDevice::advance_next_writable(TrackProfile& track, Lba next) noexcept {
  track.next_writable_address = std::max(track.next_writable_address, next);
  // 空きを Free Blocks から求める側が、書いた後も書く前の空きを返さないようにする。
  const Lba end = track.start + track.size;
  track.free_blocks = end > track.next_writable_address ? end - track.next_writable_address : 0;
  if (track.next_writable_address >= end) {
    track.next_writable_valid = false;
  }
}

CommandOutcome ImageOpticalDevice::execute_reserve_track(std::span<const std::byte> cdb) {
  constexpr std::byte kReservationByLba{0x01};
  if (cdb.size() < kReserveTrackCdbSize || cdb[1] != kReservationByLba || !is_sequential()) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }
  const auto lba = static_cast<Lba>(scsi_be32(cdb, 2));
  if (lba >= total_blocks()) {
    return make_illegal_request(kAscLbaOutOfRange);
  }
  std::vector<TrackProfile>& tracks = config_.media.tracks;
  const auto track = std::ranges::find_if(
      tracks, [lba](const TrackProfile& candidate) { return can_split(candidate, lba); });
  if (track == tracks.end()) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  const std::uint64_t later_blocks = track->start + track->size - lba;
  track->size = lba - track->start;
  advance_next_writable(*track, track->next_writable_address);
  tracks.insert(std::next(track), TrackProfile{.session = track->session,
                                               .start = lba,
                                               .size = later_blocks,
                                               .next_writable_address = lba,
                                               .last_recorded_address = 0,
                                               .next_writable_valid = true,
                                               .last_recorded_valid = false,
                                               .free_blocks = later_blocks});
  return record_media_state() ? make_good(0) : make_write_error();
}

CommandOutcome ImageOpticalDevice::execute_format_unit(std::span<const std::byte> cdb,
                                                       const DataBuffer& data) {
  constexpr std::byte kFormatWithDescriptor{0x11};
  if (cdb.size() < kFormatUnitCdbSize || cdb[1] != kFormatWithDescriptor) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }
  if (data.buffer.size() < kFormatParameterListSize) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }
  if (!has_supported_format_parameters(data.buffer)) {
    return make_illegal_request(kAscInvalidFieldInParameterList);
  }
  if (!is_sequential() && config_.media.current_profile != kProfileBdRe) {
    return make_check_condition(SenseData{.sense_key = kSenseKeyIllegalRequest,
                                          .asc = kAscCannotWriteMedium,
                                          .ascq = kAscqIncompatibleFormat});
  }
  if (is_sequential() && config_.media.disc_status != 0) {
    return make_check_condition(SenseData{.sense_key = kSenseKeyIllegalRequest,
                                          .asc = kAscCannotWriteMedium,
                                          .ascq = kAscqCannotFormatIncompatibleMedium});
  }
  formatter_.start(config_.format_polls, config_.format_failure);
  return make_good(0);
}

CommandOutcome ImageOpticalDevice::execute_request_sense(std::span<const std::byte> cdb,
                                                         DataBuffer& data) {
  if (cdb.size() < kRequestSenseCdbSize) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }
  const std::size_t length =
      std::min<std::size_t>(std::to_integer<std::uint8_t>(cdb[4]), kRequestSenseDataSize);
  if (data.buffer.size() < length) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }

  std::array<std::byte, kRequestSenseDataSize> sense{};
  const FormatPoll poll = formatter_.poll();
  if (poll.state == FormatPoll::State::kInProgress) {
    put_fixed_sense(sense,
                    SenseData{.sense_key = kSenseKeyNotReady,
                              .asc = kAscLogicalUnitNotReady,
                              .ascq = kAscqFormatInProgress},
                    poll.progress);
  } else if (poll.state == FormatPoll::State::kFailed) {
    put_fixed_sense(sense, poll.failure, std::nullopt);
  } else if (poll.state == FormatPoll::State::kCompleted && !complete_format()) {
    put_fixed_sense(sense,
                    SenseData{.sense_key = kSenseKeyMediumError, .asc = kAscWriteError, .ascq = 0},
                    std::nullopt);
  } else {
    put_fixed_sense(sense, SenseData{}, std::nullopt);
  }
  std::ranges::copy(std::span<const std::byte>{sense}.first(length), data.buffer.begin());
  return make_good(length);
}

CommandOutcome ImageOpticalDevice::execute_read_format_capacities(std::span<const std::byte> cdb,
                                                                  DataBuffer& data) const {
  constexpr std::byte kCapacityDescriptorSize{8};
  const std::optional<std::size_t> length =
      transfer_length(cdb, data, kFormatCapacitiesResponseSize);
  if (!length.has_value()) {
    return make_illegal_request(kAscInvalidFieldInCdb);
  }
  std::array<std::byte, kFormatCapacitiesResponseSize> response{};
  response[3] = kCapacityDescriptorSize;
  const std::uint64_t capacity = config_.media.capacity_blocks.value_or(total_blocks());
  scsi_put_be32(response, 4, static_cast<std::uint32_t>(capacity));
  response[8] = capacity_descriptor_type();
  std::ranges::copy(std::span<const std::byte>{response}.first(*length), data.buffer.begin());
  return make_good(*length);
}

bool ImageOpticalDevice::complete_format() {
  MediaProfile& media = config_.media;
  if (is_sequential()) {
    media.disc_status = 1;
    media.pow_feature = true;
    media.tracks = {TrackProfile{.session = 1,
                                 .start = 0,
                                 .size = total_blocks(),
                                 .next_writable_address = 0,
                                 .last_recorded_address = 0,
                                 .next_writable_valid = true,
                                 .last_recorded_valid = false,
                                 .free_blocks = total_blocks()}};
    media.unrecorded_from_tracks = true;
    media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  } else {
    media.disc_status = 2;
    media.last_session_state = 3;
  }
  return record_media_state();
}

bool ImageOpticalDevice::record_media_state() {
  if (record_sink_ == nullptr) {
    return true;
  }
  const Result<void> written = record_sink_->recorded(0, {}, media_to_record({}));
  return written.error_if_failed() == nullptr;
}

std::byte ImageOpticalDevice::capacity_descriptor_type() const noexcept {
  constexpr std::byte kUnformattedMedia{0x01};
  constexpr std::byte kFormattedMedia{0x02};
  constexpr std::byte kUnknownCapacity{0x03};
  const MediaProfile& media = config_.media;
  if (media.disc_status == 0) {
    return kUnformattedMedia;
  }
  if (!is_sequential()) {
    return kFormattedMedia;
  }
  return media.pow_feature.value_or(false) || has_closed_session() ? kFormattedMedia
                                                                   : kUnknownCapacity;
}

bool ImageOpticalDevice::has_closed_session() const noexcept {
  constexpr std::uint8_t kSessionComplete = 3;
  if (config_.media.last_session_state == kSessionComplete) {
    return true;
  }
  std::uint16_t lowest = std::numeric_limits<std::uint16_t>::max();
  std::uint16_t highest = 0;
  for (const TrackProfile& track : config_.media.tracks) {
    lowest = std::min(lowest, track.session);
    highest = std::max(highest, track.session);
  }
  return lowest < highest;
}

bool ImageOpticalDevice::is_bd_write_current() const noexcept {
  constexpr std::uint8_t kIncomplete = 1;
  const MediaProfile& media = config_.media;
  const bool is_formatted_bd_re = media.current_profile == kProfileBdRe && media.disc_status != 0;
  const bool is_appendable_bd_r =
      is_sequential() && media.pow_feature.value_or(false) && media.disc_status == kIncomplete;
  return media.bd_write_feature.value_or(is_formatted_bd_re || is_appendable_bd_r);
}

bool ImageOpticalDevice::refuses_streaming(std::span<const std::byte> cdb) const noexcept {
  constexpr std::uint8_t kForceUnitAccessBit = 0x08;
  const bool has_fua = (std::to_integer<std::uint8_t>(cdb[1]) & kForceUnitAccessBit) != 0;
  return is_streaming(cdb) && (has_fua || !accepts_streaming());
}

bool ImageOpticalDevice::refuses_vnr(std::span<const std::byte> cdb) const noexcept {
  return is_vnr(cdb) && (!config_.media.bd_write_svnr || !is_bd_write_current());
}

bool ImageOpticalDevice::accepts_streaming() const noexcept {
  const std::optional<RealTimeStreaming>& streaming = config_.media.real_time_streaming;
  return streaming.has_value() && streaming->current && streaming->stream_writing;
}

bool ImageOpticalDevice::needs_format() const noexcept {
  return config_.media.current_profile == kProfileBdRe && config_.media.disc_status == 0;
}

bool ImageOpticalDevice::is_sequential() const noexcept {
  return config_.media.current_profile == kProfileBdRSequential;
}

MediaProfile ImageOpticalDevice::media_to_record(std::span<const BufferedExtent> waiting) const {
  if (!is_sequential()) {
    return config_.media;
  }
  MediaProfile media = config_.media;
  for (const BufferedExtent& extent : waiting) {
    rewind_next_writable(media, extent.start);
  }
  const std::optional<Lba> pending = write_buffer_.pending_start();
  if (pending.has_value()) {
    rewind_next_writable(media, *pending);
  }
  return media;
}

void ImageOpticalDevice::rewind_next_writable(MediaProfile& media, Lba lba) noexcept {
  for (TrackProfile& track : media.tracks) {
    if (track_contains(track, lba)) {
      track.next_writable_address = std::min(track.next_writable_address, lba);
      track.next_writable_valid = true;
    }
  }
}

bool ImageOpticalDevice::is_unrecorded(Lba lba) const noexcept {
  const MediaProfile& media = config_.media;
  if (!media.unrecorded_from_tracks) {
    return media.unrecorded_start.has_value() && lba >= *media.unrecorded_start;
  }
  for (const TrackProfile& track : media.tracks) {
    if (track_contains(track, lba)) {
      return is_unrecorded_in_track(track, lba);
    }
  }
  return false;
}

bool ImageOpticalDevice::is_unrecorded_in_track(const TrackProfile& track, Lba lba) noexcept {
  if (track.last_recorded_valid) {
    return lba > track.last_recorded_address;
  }
  if (track.next_writable_valid) {
    return lba >= track.next_writable_address;
  }
  return false;
}

bool ImageOpticalDevice::touches_unrecorded(Lba lba, std::uint32_t block_count) const noexcept {
  for (Lba block = lba; block < lba + block_count; ++block) {
    if (is_unrecorded(block)) {
      return true;
    }
  }
  return false;
}

void ImageOpticalDevice::clear_unrecorded(Lba lba, std::span<std::byte> buffer) const noexcept {
  const std::size_t block_count = buffer.size() / kLogicalBlockSize;
  for (std::size_t index = 0; index < block_count; ++index) {
    if (is_unrecorded(lba + index)) {
      std::ranges::fill(buffer.subspan(index * kLogicalBlockSize, kLogicalBlockSize), std::byte{0});
    }
  }
}

}  // namespace rurifs
