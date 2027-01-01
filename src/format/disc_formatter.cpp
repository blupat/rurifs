#include "rurifs/format/disc_formatter.hpp"

#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>

#include "rurifs/common/error.hpp"
#include "rurifs/device/media_probe.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/udf/format_image.hpp"
#include "rurifs/udf/logical_formatter.hpp"

namespace rurifs {
namespace {

Error rejected(ErrorCode code, std::string detail) {
  return Error{
      .code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = std::move(detail)};
}

Result<void> check_formattable(MediaType media) {
  if (media != MediaType::kBdR && media != MediaType::kBdRe) {
    return rejected(ErrorCode::kUnsupportedFormat, "only BD-R and BD-RE can be formatted");
  }
  return {};
}

Result<void> check_pseudo_overwrite(const MediaInfo& media) {
  if (media.sequential_without_pow) {
    return rejected(ErrorCode::kUnsupportedFormat,
                    "BD-R without Pseudo Overwrite cannot be formatted");
  }
  return {};
}

}  // namespace

DiscFormatter::DiscFormatter(DeviceIoLock& lock, WaitClock& clock, FormatProgress& progress,
                             Logger& logger, Config config)
    : lock_(lock),
      clock_(clock),
      progress_(progress),
      logger_(logger),
      config_(std::move(config)) {}

Result<void> DiscFormatter::format() {
  const Result<std::optional<Error>> acquired = acquire_medium();
  const std::optional<Error>* not_ready = acquired.value_or_null();
  if (not_ready == nullptr) {
    return *acquired.error_if_failed();
  }
  Result<void> stages = run_stages(*not_ready);
  release_medium();
  return stages;
}

Result<std::optional<Error>> DiscFormatter::acquire_medium() {
  DeviceSession session = lock_.begin_session("format-ready");
  ReadyWaiter waiter(clock_, logger_, ReadyWaiter::Config{});
  const Result<void> ready = waiter.wait(session);
  std::optional<Error> tolerated;
  const Error* not_ready = ready.error_if_failed();
  if (not_ready != nullptr) {
    if (!config_.force || !not_ready->sense.has_value() ||
        !is_medium_format_corrupted(*not_ready->sense)) {
      return *not_ready;
    }
    tolerated = *not_ready;
  }
  const Result<void> prevented = session.prevent_medium_removal();
  const Error* removable = prevented.error_if_failed();
  if (removable != nullptr) {
    return *removable;
  }
  return tolerated;
}

Result<void> DiscFormatter::run_stages(const std::optional<Error>& not_ready) {
  const MediaInfo media = identify_profile(lock_, logger_);
  if (not_ready.has_value() && media.type != MediaType::kBdRe) {
    return *not_ready;
  }
  const Result<void> formattable = check_formattable(media.type);
  const Error* unformattable = formattable.error_if_failed();
  if (unformattable != nullptr) {
    return *unformattable;
  }
  const Result<MediaType> prepared = prepare_stages(media);
  const MediaType* ready = prepared.value_or_null();
  if (ready == nullptr) {
    return *prepared.error_if_failed();
  }
  return run_logical_format(*ready);
}

Result<MediaType> DiscFormatter::prepare_stages(const MediaInfo& media) {
  if (media.type == MediaType::kBdRe && config_.force) {
    return run_physical_format();
  }
  const Result<CapacityDescriptorType> capacity = read_capacity_type();
  const CapacityDescriptorType* type = capacity.value_or_null();
  if (type == nullptr) {
    return *capacity.error_if_failed();
  }
  if (*type == CapacityDescriptorType::kUnformatted) {
    return run_physical_format();
  }
  if (*type == CapacityDescriptorType::kUnknownCapacity && media.type == MediaType::kBdR) {
    return rejected(ErrorCode::kUnsupportedFormat, "the physical format state is unknown");
  }
  return prepare_not_blank(media);
}

Result<MediaType> DiscFormatter::prepare_not_blank(const MediaInfo& media) {
  const Result<void> overwritable = check_pseudo_overwrite(media);
  const Error* sequential = overwritable.error_if_failed();
  if (sequential != nullptr) {
    return *sequential;
  }
  if (media.type == MediaType::kBdR) {
    const Result<bool> judged = is_physical_format_only();
    const bool* format_only = judged.value_or_null();
    if (format_only == nullptr) {
      return *judged.error_if_failed();
    }
    if (!*format_only) {
      return rejected(ErrorCode::kUnsupportedFormat, "a recorded BD-R cannot be formatted again");
    }
  }
  if (!config_.force) {
    return rejected(ErrorCode::kInvalidOption,
                    "the medium is not blank; use --force to format it anyway");
  }
  return media.type;
}

Result<bool> DiscFormatter::is_physical_format_only() {
  DeviceSession session = lock_.begin_session("format-tracks");
  const Result<DiscInformation> disc = session.read_disc_information();
  const DiscInformation* read_disc = disc.value_or_null();
  if (read_disc == nullptr) {
    return *disc.error_if_failed();
  }
  if (read_disc->last_track != 1) {
    return false;
  }
  const Result<TrackInformation> track = session.read_track_information(1);
  const TrackInformation* read_track = track.value_or_null();
  if (read_track == nullptr) {
    return *track.error_if_failed();
  }
  return read_track->next_writable_valid && read_track->next_writable_address == 0;
}

void DiscFormatter::release_medium() {
  DeviceSession session = lock_.begin_session("format-release");
  const Result<void> allowed = session.allow_medium_removal();
  const Error* failure = allowed.error_if_failed();
  if (failure == nullptr) {
    return;
  }
  std::string message = "format: cannot allow medium removal: ";
  message.append(to_string(failure->code));
  logger_.log(LogLevel::kWarn, std::source_location::current(), message);
}

Result<CapacityDescriptorType> DiscFormatter::read_capacity_type() {
  DeviceSession session = lock_.begin_session("format-capacity");
  const Result<FormatCapacity> capacity = session.read_format_capacities();
  const FormatCapacity* read = capacity.value_or_null();
  if (read == nullptr) {
    return *capacity.error_if_failed();
  }
  return read->type;
}

Result<MediaType> DiscFormatter::run_physical_format() {
  progress_.begin_physical();
  {
    DeviceSession session = lock_.begin_session("format-physical");
    const Result<void> started = session.format_unit();
    const Error* refused = started.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
    const Result<void> completed = wait_for_physical_format(session);
    const Error* failed = completed.error_if_failed();
    if (failed != nullptr) {
      return *failed;
    }
  }
  const MediaInfo media = identify_profile(lock_, logger_);
  const Result<void> overwritable = check_pseudo_overwrite(media);
  const Error* sequential = overwritable.error_if_failed();
  if (sequential != nullptr) {
    return *sequential;
  }
  return media.type;
}

Result<void> DiscFormatter::wait_for_physical_format(DeviceSession& session) {
  for (;;) {
    clock_.sleep_for(kPollInterval);
    const Result<DriveSense> polled = session.request_sense();
    const DriveSense* drive = polled.value_or_null();
    if (drive == nullptr) {
      return *polled.error_if_failed();
    }
    if (is_unit_attention(drive->sense)) {
      return Error{.code = ErrorCode::kMediaChanged,
                   .sense = drive->sense,
                   .lba = std::nullopt,
                   .detail = "the drive reported a change while waiting for the physical format"};
    }
    if (!is_format_in_progress(drive->sense)) {
      if (drive->sense.sense_key == kSenseKeyNoSense) {
        return {};
      }
      return Error{.code = ErrorCode::kDeviceIo,
                   .sense = drive->sense,
                   .lba = std::nullopt,
                   .detail = "the physical format failed"};
    }
    progress_.report_physical(drive->progress);
  }
}

Result<void> DiscFormatter::run_logical_format(MediaType media) {
  const Result<FormatIdentity> identity = make_format_identity(config_.random_source);
  const FormatIdentity* made = identity.value_or_null();
  if (made == nullptr) {
    return *identity.error_if_failed();
  }
  progress_.begin_logical();
  DeviceSession session = lock_.begin_session("format-logical");
  const Result<void> recorded = LogicalFormatter::format(session, media, *made);
  const Error* failure = recorded.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  progress_.finish();
  return {};
}

}  // namespace rurifs
