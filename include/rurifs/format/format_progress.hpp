#ifndef RURIFS_FORMAT_FORMAT_PROGRESS_HPP
#define RURIFS_FORMAT_FORMAT_PROGRESS_HPP

#include <cstdint>
#include <optional>
#include <ostream>
#include <string_view>

#include "rurifs/common/logger.hpp"

namespace rurifs {

class FormatProgress {
 public:
  FormatProgress(std::ostream& out, Logger& logger, bool is_interactive) noexcept;

  void begin_physical();

  void report_physical(std::optional<std::uint16_t> progress);

  void begin_logical();

  void finish();

 private:
  void announce(std::string_view message);

  std::ostream& out_;
  Logger& logger_;
  bool is_interactive_;
  std::optional<std::uint32_t> last_percent_;
};

}  // namespace rurifs

#endif  // RURIFS_FORMAT_FORMAT_PROGRESS_HPP
