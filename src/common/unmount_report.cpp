#include "rurifs/common/unmount_report.hpp"

#include <random>

namespace rurifs {

std::string_view message_of(UnmountOutcome outcome) noexcept {
  switch (outcome) {
    case UnmountOutcome::kSucceeded:
      return "unmounted; the disc can be removed";
    case UnmountOutcome::kNotFlushed:
      return "some changes could not be recorded on the disc; see the system log";
    case UnmountOutcome::kMediumChanged:
      return "the disc was changed or removed while it was mounted";
    case UnmountOutcome::kSessionFailed:
      return "the FUSE session ended with an error; see the system log";
  }
  return "unknown result";
}

std::string new_mount_source() {
  std::random_device random;
  return "rurifs-" + std::to_string(random());
}

std::string unmount_endpoint_name(std::string_view source) {
  return "rurifs-unmount/" + std::string{source};
}

}  // namespace rurifs
