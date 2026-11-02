#ifndef BLURAYFS_COMMON_PARSE_FAILURE_HPP
#define BLURAYFS_COMMON_PARSE_FAILURE_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/types.hpp"

namespace blurayfs {

enum class FailureAction : std::uint8_t { kSkipped, kExcluded, kTruncated, kContinued };

[[nodiscard]] std::string_view to_string(FailureAction action) noexcept;

struct ParseFailure {
  LogicalBlockAddress location;
  std::string_view descriptor;
  ErrorCode error;
  FailureAction action = FailureAction::kContinued;
  std::optional<std::string> path;
  std::string detail;
};

class ParseFailureLog {
 public:
  explicit ParseFailureLog(std::size_t max_entries);

  void record(ParseFailure failure);

  [[nodiscard]] std::span<const ParseFailure> entries() const noexcept;

  [[nodiscard]] std::size_t total() const noexcept;

  [[nodiscard]] bool empty() const noexcept;

  [[nodiscard]] bool truncated() const noexcept;

 private:
  std::vector<ParseFailure> entries_;
  std::size_t max_entries_;
  std::size_t total_ = 0;
};

}  // namespace blurayfs

#endif  // BLURAYFS_COMMON_PARSE_FAILURE_HPP
