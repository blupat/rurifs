#ifndef RURIFS_FUSE_UNMOUNT_ENDPOINT_HPP
#define RURIFS_FUSE_UNMOUNT_ENDPOINT_HPP

#include <optional>
#include <string_view>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/socket_calls.hpp"
#include "rurifs/common/unmount_report.hpp"

namespace rurifs {

class UnmountEndpoint {
 public:
  explicit UnmountEndpoint(SocketCalls& calls) noexcept;
  ~UnmountEndpoint();
  UnmountEndpoint(const UnmountEndpoint&) = delete;
  UnmountEndpoint& operator=(const UnmountEndpoint&) = delete;

  [[nodiscard]] Result<void> open(std::string_view source);
  void stop_accepting();
  void set_outcome(UnmountOutcome outcome) noexcept;

 private:
  SocketCalls& calls_;
  std::optional<ScopedFd> listener_;
  std::vector<ScopedFd> waiters_;
  std::optional<UnmountOutcome> outcome_;
};

void open_unmount_endpoint(UnmountEndpoint& endpoint, std::string_view source, Logger& logger);

[[nodiscard]] UnmountOutcome unmount_outcome_of(int loop_result, bool has_medium_changed,
                                                bool is_flushed) noexcept;

}  // namespace rurifs

#endif  // RURIFS_FUSE_UNMOUNT_ENDPOINT_HPP
