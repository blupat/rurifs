#include "rurifs/device/device_io_lock.hpp"

#include <algorithm>
#include <array>
#include <source_location>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "rurifs/device/sense_data.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kDeferredErrorLimit = 4;

constexpr std::uint8_t kStartBit = 0x01;
constexpr std::uint8_t kLoadEjectBit = 0x02;
constexpr std::uint8_t kPreventBit = 0x01;

ErrorCode sense_to_code(const SenseData& sense) noexcept {
  if (is_tray_open(sense)) {
    return ErrorCode::kTrayOpen;
  }
  if (is_no_medium(sense)) {
    return ErrorCode::kNoMedium;
  }
  return ErrorCode::kDeviceIo;
}

std::array<std::byte, kPreventAllowCdbSize> make_prevent_allow_cdb(bool prevent) {
  std::array<std::byte, kPreventAllowCdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodePreventAllowMediumRemoval);
  cdb[4] = prevent ? std::byte{kPreventBit} : std::byte{0};
  return cdb;
}

Error medium_changed_error(std::optional<SenseData> sense, std::optional<Lba> lba) {
  return Error{.code = ErrorCode::kMediaChanged,
               .sense = sense,
               .lba = lba,
               .detail = "medium changed while mounted"};
}

bool is_prevent_allow(std::span<const std::byte> cdb) noexcept {
  return std::to_integer<std::uint8_t>(cdb.front()) == kOpcodePreventAllowMediumRemoval;
}

bool is_blocked(const MediumWatch& medium, std::span<const std::byte> cdb) noexcept {
  return medium.has_changed() && !is_prevent_allow(cdb);
}

bool detects_medium_change(const MediumWatch& medium, const SenseData& sense) noexcept {
  return medium.is_removal_prevented() && is_medium_change(sense);
}

std::array<std::byte, kRead10CdbSize> make_read10_cdb(Lba lba, std::uint16_t block_count,
                                                      bool force_unit_access) {
  constexpr std::uint8_t kForceUnitAccess = 0x08;
  std::array<std::byte, kRead10CdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeRead10);
  cdb[1] = static_cast<std::byte>(force_unit_access ? kForceUnitAccess : 0);
  scsi_put_be32(cdb, 2, static_cast<std::uint32_t>(lba));
  cdb[7] = static_cast<std::byte>((block_count >> 8U) & 0xFFU);
  cdb[8] = static_cast<std::byte>(block_count & 0xFFU);
  return cdb;
}

std::array<std::byte, kWrite12CdbSize> make_write12_cdb(Lba lba, std::uint32_t block_count,
                                                        WriteStyle style) {
  constexpr std::byte kStreaming{0x80};
  constexpr std::byte kVnr{0x40};
  std::array<std::byte, kWrite12CdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeWrite12);
  scsi_put_be32(cdb, 2, static_cast<std::uint32_t>(lba));
  scsi_put_be32(cdb, 6, block_count);
  if (style == WriteStyle::kStreaming) {
    cdb[10] = kStreaming;
  } else if (style == WriteStyle::kVnr) {
    cdb[10] = kVnr;
  }
  return cdb;
}

std::array<std::byte, kSynchronizeCacheCdbSize> make_synchronize_cache_cdb() {
  std::array<std::byte, kSynchronizeCacheCdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeSynchronizeCache);
  return cdb;
}

std::array<std::byte, kReserveTrackCdbSize> make_reserve_track_cdb(Lba lba) {
  constexpr std::byte kReservationByLba{0x01};
  std::array<std::byte, kReserveTrackCdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeReserveTrack);
  cdb[1] = kReservationByLba;
  scsi_put_be32(cdb, 2, static_cast<std::uint32_t>(lba));
  return cdb;
}

std::array<std::byte, kFormatUnitCdbSize> make_format_unit_cdb() {
  constexpr std::byte kFormatWithDescriptor{0x11};
  std::array<std::byte, kFormatUnitCdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeFormatUnit);
  cdb[1] = kFormatWithDescriptor;
  return cdb;
}

std::array<std::byte, kFormatParameterListSize> make_format_parameter_list() {
  constexpr std::byte kImmed{0x02};
  constexpr std::byte kFormatDescriptorLength{0x08};
  std::array<std::byte, kFormatParameterListSize> parameters{};
  parameters[1] = kImmed;
  parameters[3] = kFormatDescriptorLength;
  return parameters;
}

std::array<std::byte, kRequestSenseCdbSize> make_request_sense_cdb() {
  std::array<std::byte, kRequestSenseCdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeRequestSense);
  cdb[4] = static_cast<std::byte>(kRequestSenseDataSize);
  return cdb;
}

std::array<std::byte, kGetConfigurationCdbSize> make_parameter_cdb(
    std::uint8_t opcode, std::uint16_t allocation_length) {
  std::array<std::byte, kGetConfigurationCdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(opcode);
  cdb[7] = static_cast<std::byte>((allocation_length >> 8U) & 0xFFU);
  cdb[8] = static_cast<std::byte>(allocation_length & 0xFFU);
  return cdb;
}

std::array<std::byte, kGetConfigurationCdbSize> make_single_feature_cdb(std::uint16_t feature) {
  auto cdb = make_parameter_cdb(kOpcodeGetConfiguration, kConfigurationHeaderSize + 8);
  cdb[1] = std::byte{0x02};  // RT: Starting Feature Number の Feature Descriptor だけを返す
  scsi_put_be16(cdb, 2, feature);
  return cdb;
}

static_assert(!std::is_copy_constructible_v<DeviceSession>, "DeviceSession はコピー構築できない");
static_assert(!std::is_move_constructible_v<DeviceSession>, "DeviceSession はムーブ構築できない");
static_assert(!std::is_copy_assignable_v<DeviceSession>, "DeviceSession はコピー代入できない");
static_assert(!std::is_move_assignable_v<DeviceSession>, "DeviceSession はムーブ代入できない");

}  // namespace

DeviceSession::DeviceSession(OpticalDevice& device, Statistics& statistics,
                             std::unique_lock<std::mutex> held, MediumWatch& medium,
                             std::uint32_t unit_attention_retry_limit,
                             std::chrono::milliseconds timeout,
                             std::chrono::milliseconds start_stop_unit_timeout,
                             RecoveredBlocks& recovered, CachedWrites& cached_writes)
    : device_(device),
      statistics_(statistics),
      held_(std::move(held)),
      medium_(medium),
      ua_budget_(unit_attention_retry_limit),
      timeout_(timeout),
      start_stop_unit_timeout_(start_stop_unit_timeout),
      recovered_(recovered),
      cached_writes_(cached_writes) {}

RecoveredBlocks& DeviceSession::recovered() noexcept { return recovered_; }

std::uint32_t DeviceSession::max_transfer_blocks() const {
  return device_.capabilities().max_transfer_blocks;
}

Result<CommandOutcome> DeviceSession::issue(std::span<const std::byte> cdb, DataBuffer& data,
                                            std::optional<Lba> lba) {
  return issue(cdb, data, lba, timeout_);
}

Result<CommandOutcome> DeviceSession::issue(std::span<const std::byte> cdb, DataBuffer& data,
                                            std::optional<Lba> lba,
                                            std::chrono::milliseconds timeout) {
  Result<CommandOutcome> outcome = issue_within_budget(cdb, data, lba, timeout);
  if (outcome.value_or_null() != nullptr) {
    ua_budget_.reset();
  }
  return outcome;
}

Result<CommandOutcome> DeviceSession::issue_within_budget(std::span<const std::byte> cdb,
                                                          DataBuffer& data, std::optional<Lba> lba,
                                                          std::chrono::milliseconds timeout) {
  if (is_blocked(medium_, cdb)) {
    return medium_changed_error(std::nullopt, lba);
  }
  std::uint32_t reissued = 0;
  for (;;) {
    add_counter(statistics_.commands_issued, 1);
    Result<CommandOutcome> outcome = device_.execute(cdb, data, timeout);
    const CommandOutcome* completed = outcome.value_or_null();
    if (completed == nullptr) {
      return outcome;
    }
    if (completed->status == kScsiStatusGood) {
      return outcome;
    }
    if (!completed->sense.has_value()) {
      return Error{.code = ErrorCode::kDeviceIo,
                   .sense = std::nullopt,
                   .lba = lba,
                   .detail = "command failed without sense data"};
    }

    const SenseData sense = *completed->sense;
    if (sense.is_deferred && reissued < kDeferredErrorLimit && cached_writes_.lose()) {
      ++reissued;
      continue;
    }
    if (!is_unit_attention(sense)) {
      return failure_from(sense, lba);
    }
    // UNIT ATTENTION はコマンドが実行されなかったことを意味する。同じ CDB を
    // そのまま投げ直してよい。
    const Result<void> retry = prepare_retry(cdb, sense, lba);
    const Error* stopped = retry.error_if_failed();
    if (stopped != nullptr) {
      return *stopped;
    }
  }
}

Result<void> DeviceSession::prepare_retry(std::span<const std::byte> cdb, const SenseData& sense,
                                          std::optional<Lba> lba) {
  if (detects_medium_change(medium_, sense)) {
    medium_.report_change();
    return medium_changed_error(sense, lba);
  }
  if (is_power_on_or_reset(sense)) {
    static_cast<void>(cached_writes_.lose());
  }
  if (!ua_budget_.consume()) {
    return Error{.code = ErrorCode::kUnitAttentionExhausted,
                 .sense = sense,
                 .lba = lba,
                 .detail = "unit attention retry budget exhausted"};
  }
  add_counter(statistics_.unit_attention_retries, 1);
  return reestablish_after_reset(cdb, sense);
}

Error DeviceSession::failure_from(const SenseData& sense, std::optional<Lba> lba) {
  if (medium_.is_watching() && is_no_medium(sense)) {
    medium_.report_change();
    return medium_changed_error(sense, lba);
  }
  return Error{
      .code = sense_to_code(sense), .sense = sense, .lba = lba, .detail = "command failed"};
}

Result<void> DeviceSession::reestablish_after_reset(std::span<const std::byte> cdb,
                                                    const SenseData& sense) {
  if (!medium_.is_removal_prevented() || !is_power_on_or_reset(sense) || is_prevent_allow(cdb)) {
    return {};
  }
  const auto prevent_cdb = make_prevent_allow_cdb(true);
  DataBuffer data{};
  Result<CommandOutcome> outcome = issue_within_budget(prevent_cdb, data, std::nullopt, timeout_);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return {};
}

Result<void> DeviceSession::test_unit_ready() {
  std::array<std::byte, kTestUnitReadyCdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeTestUnitReady);

  DataBuffer data{};
  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return {};
}

Result<void> DeviceSession::start_unit(bool load_medium) {
  std::array<std::byte, kStartStopUnitCdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeStartStopUnit);
  cdb[4] = load_medium ? std::byte{kStartBit | kLoadEjectBit} : std::byte{kStartBit};

  DataBuffer data{};
  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt, start_stop_unit_timeout_);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return {};
}

Result<void> DeviceSession::eject_medium() {
  std::array<std::byte, kStartStopUnitCdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeStartStopUnit);
  cdb[4] = std::byte{kLoadEjectBit};

  DataBuffer data{};
  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return {};
}

Result<bool> DeviceSession::can_load_medium() {
  const auto cdb = make_single_feature_cdb(kFeatureRemovableMedium);

  std::array<std::byte, kConfigurationHeaderSize + 8> buffer{};
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};

  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return parse_removable_medium_load(
      std::span<const std::byte>{buffer}.first(std::min(completed->transferred, buffer.size())));
}

Result<bool> DeviceSession::can_vnr_write() {
  const auto cdb = make_single_feature_cdb(kFeatureBdWrite);

  std::array<std::byte, kConfigurationHeaderSize + 8> buffer{};
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};

  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return parse_vnr_writing(
      std::span<const std::byte>{buffer}.first(std::min(completed->transferred, buffer.size())));
}

Result<bool> DeviceSession::can_stream_write() {
  const auto cdb = make_single_feature_cdb(kFeatureRealTimeStreaming);

  std::array<std::byte, kConfigurationHeaderSize + 8> buffer{};
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};

  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return parse_stream_writing(
      std::span<const std::byte>{buffer}.first(std::min(completed->transferred, buffer.size())));
}

Result<void> DeviceSession::prevent_medium_removal() {
  const auto cdb = make_prevent_allow_cdb(true);
  DataBuffer data{};
  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  medium_.set_removal_prevented(true);
  return {};
}

Result<void> DeviceSession::allow_medium_removal() {
  medium_.set_removal_prevented(false);
  const auto cdb = make_prevent_allow_cdb(false);
  DataBuffer data{};
  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return {};
}

Result<Capacity> DeviceSession::read_capacity() {
  std::array<std::byte, kReadCapacity10CdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeReadCapacity10);

  std::array<std::byte, kReadCapacity10DataSize> buffer{};
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};

  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  // 転送が短いまま成功を返すバックエンドを信用しない。ゼロ初期化した
  // バッファをそのまま読むと、容量 0 が正常値として通ってしまう。
  if (completed->transferred < kReadCapacity10DataSize) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "read capacity returned a short transfer"};
  }

  return Capacity{.last_lba = scsi_be32(buffer, 0), .block_length = scsi_be32(buffer, 4)};
}

Result<Configuration> DeviceSession::get_configuration() {
  const auto cdb = make_parameter_cdb(kOpcodeGetConfiguration, kConfigurationHeaderSize);

  std::array<std::byte, kConfigurationHeaderSize> buffer{};
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};

  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  // 転送が短いまま成功を返すバックエンドを信用しない。ゼロ初期化したバッファを
  // そのまま解釈すると、Current Profile 0 が正常値として通ってしまう。
  return parse_configuration(
      std::span<const std::byte>{buffer}.first(std::min(completed->transferred, buffer.size())));
}

Result<bool> DeviceSession::get_feature_current(std::uint16_t feature) {
  const auto cdb = make_single_feature_cdb(feature);

  std::array<std::byte, kConfigurationHeaderSize + 8> buffer{};
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};

  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return parse_feature_current(
      std::span<const std::byte>{buffer}.first(std::min(completed->transferred, buffer.size())),
      feature);
}

Result<DiscInformation> DeviceSession::read_disc_information() {
  const auto cdb = make_parameter_cdb(kOpcodeReadDiscInformation, kDiscInformationResponseSize);

  std::array<std::byte, kDiscInformationResponseSize> buffer{};
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};

  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return parse_disc_information(
      std::span<const std::byte>{buffer}.first(std::min(completed->transferred, buffer.size())));
}

Result<TrackInformation> DeviceSession::read_track_information(std::uint16_t track) {
  auto cdb = make_parameter_cdb(kOpcodeReadTrackInformation, kTrackInformationResponseSize);
  cdb[1] = std::byte{0x01};  // アドレス種別: トラック番号
  scsi_put_be32(cdb, 2, track);

  std::array<std::byte, kTrackInformationResponseSize> buffer{};
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};

  Result<CommandOutcome> outcome = issue(cdb, data, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return parse_track_information(
      std::span<const std::byte>{buffer}.first(std::min(completed->transferred, buffer.size())));
}

Result<std::size_t> DeviceSession::read10(Lba lba, std::uint16_t block_count,
                                          std::span<std::byte> out) {
  const Result<void> checked = check_read(lba, block_count, out.size());
  const Error* refused = checked.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  const Lba end = lba + block_count;
  std::size_t filled = 0;
  for (Lba at = lba; at < end;) {
    const std::span<std::byte> rest = out.subspan((at - lba) * kLogicalBlockSize);
    const std::span<const std::byte> part = recovered_.part_at(at, end);
    if (!part.empty()) {
      std::ranges::copy(part, rest.begin());
      filled += part.size();
      at += part.size() / kLogicalBlockSize;
      continue;
    }
    const Lba stop = recovered_.next_from(at, end);
    const Result<std::size_t> read =
        read_blocks(at, static_cast<std::uint16_t>(stop - at), rest, false);
    const std::size_t* transferred = read.value_or_null();
    if (transferred == nullptr) {
      return *read.error_if_failed();
    }
    filled += *transferred;
    at = stop;
  }
  return filled;
}

Result<std::size_t> DeviceSession::read10_from_medium(Lba lba, std::uint16_t block_count,
                                                      std::span<std::byte> out) {
  const Result<void> checked = check_read(lba, block_count, out.size());
  const Error* refused = checked.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  return read_blocks(lba, block_count, out, true);
}

Result<void> DeviceSession::check_read(Lba lba, std::uint16_t block_count,
                                       std::size_t out_bytes) const {
  // 分割は呼び出し側の責務 (A-11)。ここで黙って切り詰めると、呼び出し側は
  // 読めたバイト数を数えないかぎり欠損に気づけない。
  if (block_count > max_transfer_blocks()) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = lba,
                 .detail = "read exceeds the maximum transfer size of the backend"};
  }
  if (out_bytes < static_cast<std::size_t>(block_count) * kLogicalBlockSize) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = lba,
                 .detail = "destination buffer is smaller than the requested transfer"};
  }
  return {};
}

Result<std::size_t> DeviceSession::read_blocks(Lba lba, std::uint16_t block_count,
                                               std::span<std::byte> out, bool force_unit_access) {
  const std::size_t length = static_cast<std::size_t>(block_count) * kLogicalBlockSize;
  const std::array<std::byte, kRead10CdbSize> cdb =
      make_read10_cdb(lba, block_count, force_unit_access);
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = out.first(length)};

  Result<CommandOutcome> outcome = issue(cdb, data, lba);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }

  add_counter(statistics_.bytes_read, completed->transferred);
  return completed->transferred;
}

Result<void> DeviceSession::write12(Lba lba, std::span<const std::byte> data) {
  return write_blocks(lba, data, WriteStyle::kNormal);
}

Result<void> DeviceSession::write12_streaming(Lba lba, std::span<const std::byte> data) {
  return write_blocks(lba, data, WriteStyle::kStreaming);
}

Result<void> DeviceSession::write12_vnr(Lba lba, std::span<const std::byte> data) {
  return write_blocks(lba, data, WriteStyle::kVnr);
}

Result<void> DeviceSession::write_blocks(Lba lba, std::span<const std::byte> data,
                                         WriteStyle style) {
  if (data.size() % kLogicalBlockSize != 0) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = lba,
                 .detail = "write data is not a multiple of the logical block size"};
  }
  const std::size_t block_count = data.size() / kLogicalBlockSize;
  if (block_count > max_transfer_blocks()) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = lba,
                 .detail = "write exceeds the maximum transfer size of the backend"};
  }

  const std::array<std::byte, kWrite12CdbSize> cdb =
      make_write12_cdb(lba, static_cast<std::uint32_t>(block_count), style);
  std::vector<std::byte> outgoing(data.begin(), data.end());
  DataBuffer buffer{.direction = DataBuffer::Direction::kToDevice, .buffer = outgoing};

  Result<CommandOutcome> outcome = issue(cdb, buffer, lba);
  cached_writes_.add();
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return {};
}

Result<void> DeviceSession::synchronize_cache() {
  const std::array<std::byte, kSynchronizeCacheCdbSize> cdb = make_synchronize_cache_cdb();
  DataBuffer none{};

  Result<CommandOutcome> outcome = issue(cdb, none, std::nullopt);
  const bool has_lost = cached_writes_.settle();
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  if (has_lost) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the drive reported that data written earlier was not recorded"};
  }
  return {};
}

Result<void> DeviceSession::reserve_track(Lba lba) {
  const std::array<std::byte, kReserveTrackCdbSize> cdb = make_reserve_track_cdb(lba);
  DataBuffer none{};

  Result<CommandOutcome> outcome = issue(cdb, none, lba);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return {};
}

Result<void> DeviceSession::format_unit() {
  const std::array<std::byte, kFormatUnitCdbSize> cdb = make_format_unit_cdb();
  std::array<std::byte, kFormatParameterListSize> parameters = make_format_parameter_list();
  DataBuffer buffer{.direction = DataBuffer::Direction::kToDevice, .buffer = parameters};

  Result<CommandOutcome> outcome = issue(cdb, buffer, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return {};
}

Result<DriveSense> DeviceSession::request_sense() {
  const std::array<std::byte, kRequestSenseCdbSize> cdb = make_request_sense_cdb();
  std::array<std::byte, kRequestSenseDataSize> response{};
  DataBuffer buffer{.direction = DataBuffer::Direction::kFromDevice, .buffer = response};

  Result<CommandOutcome> outcome = issue(cdb, buffer, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  const std::optional<SenseData> sense = parse_sense(response);
  if (!sense.has_value()) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "REQUEST SENSE did not return fixed format sense data"};
  }
  return DriveSense{.sense = *sense, .progress = parse_progress_indication(response)};
}

Result<FormatCapacity> DeviceSession::read_format_capacities() {
  const std::array<std::byte, kGetConfigurationCdbSize> cdb =
      make_parameter_cdb(kOpcodeReadFormatCapacities, kFormatCapacitiesResponseSize);
  std::array<std::byte, kFormatCapacitiesResponseSize> response{};
  DataBuffer buffer{.direction = DataBuffer::Direction::kFromDevice, .buffer = response};

  Result<CommandOutcome> outcome = issue(cdb, buffer, std::nullopt);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }
  return parse_format_capacity(response);
}

DeviceIoLock::DeviceIoLock(OpticalDevice& device, Statistics& statistics, Logger& logger)
    : DeviceIoLock(device, statistics, logger, Config{}) {}

DeviceIoLock::DeviceIoLock(OpticalDevice& device, Statistics& statistics, Logger& logger,
                           Config config)
    : device_(device), statistics_(statistics), logger_(logger), config_(config) {}

DeviceSession DeviceIoLock::begin_session(std::string_view purpose) {
  const auto start = std::chrono::steady_clock::now();
  std::unique_lock<std::mutex> held(device_mutex_);
  const auto waited = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - start);

  record_wait(static_cast<std::uint64_t>(waited.count()), purpose);

  // ムーブ不可の型を返せるのは、prvalue が戻り値そのものを初期化するため。
  return DeviceSession{device_,
                       statistics_,
                       std::move(held),
                       medium_,
                       config_.unit_attention_retry_limit,
                       config_.timeout,
                       config_.start_stop_unit_timeout,
                       recovered_,
                       cached_writes_};
}

void DeviceIoLock::record_wait(std::uint64_t waited_us, std::string_view purpose) {
  {
    const std::lock_guard<std::mutex> guard(stats_mutex_);
    ++wait_stats_.acquisitions;
    wait_stats_.total_wait_us += waited_us;
    // 分岐を持たせない。待ち 0 の経路だけが通るとカバレッジに穴が空く。
    wait_stats_.max_wait_us = std::max(wait_stats_.max_wait_us, waited_us);
  }

  // 整形の前にレベルを見る (F-12)。
  if (!logger_.enabled(LogLevel::kTrace)) {
    return;
  }
  logger_.log(LogLevel::kTrace, std::source_location::current(),
              "device session acquired for " + std::string{purpose} + " after " +
                  std::to_string(waited_us) + " us");
}

MediumWatch& DeviceIoLock::medium() noexcept { return medium_; }

LockWaitStats DeviceIoLock::wait_statistics() const {
  const std::lock_guard<std::mutex> guard(stats_mutex_);
  return wait_stats_;
}

}  // namespace rurifs
