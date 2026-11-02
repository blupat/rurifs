#include "blurayfs/device/device_io_lock.hpp"

#include <algorithm>
#include <array>
#include <source_location>
#include <string>
#include <type_traits>
#include <utility>

#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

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

std::array<std::byte, kRead10CdbSize> make_read10_cdb(Lba lba, std::uint16_t block_count) {
  std::array<std::byte, kRead10CdbSize> cdb{};
  cdb[0] = static_cast<std::byte>(kOpcodeRead10);
  scsi_put_be32(cdb, 2, static_cast<std::uint32_t>(lba));
  cdb[7] = static_cast<std::byte>((block_count >> 8U) & 0xFFU);
  cdb[8] = static_cast<std::byte>(block_count & 0xFFU);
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
                             std::chrono::milliseconds start_stop_unit_timeout)
    : device_(device),
      statistics_(statistics),
      held_(std::move(held)),
      medium_(medium),
      ua_budget_(unit_attention_retry_limit),
      timeout_(timeout),
      start_stop_unit_timeout_(start_stop_unit_timeout) {}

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
  // 分割は呼び出し側の責務 (A-11)。ここで黙って切り詰めると、呼び出し側は
  // 読めたバイト数を数えないかぎり欠損に気づけない。
  if (block_count > max_transfer_blocks()) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = lba,
                 .detail = "read exceeds the maximum transfer size of the backend"};
  }

  const std::size_t length = static_cast<std::size_t>(block_count) * kLogicalBlockSize;
  if (out.size() < length) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = lba,
                 .detail = "destination buffer is smaller than the requested transfer"};
  }

  const std::array<std::byte, kRead10CdbSize> cdb = make_read10_cdb(lba, block_count);
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = out.first(length)};

  Result<CommandOutcome> outcome = issue(cdb, data, lba);
  const CommandOutcome* completed = outcome.value_or_null();
  if (completed == nullptr) {
    return *outcome.error_if_failed();
  }

  add_counter(statistics_.bytes_read, completed->transferred);
  return completed->transferred;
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
                       config_.start_stop_unit_timeout};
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

}  // namespace blurayfs
