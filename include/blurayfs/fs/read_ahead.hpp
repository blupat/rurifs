#ifndef BLURAYFS_FS_READ_AHEAD_HPP
#define BLURAYFS_FS_READ_AHEAD_HPP

#include <cstdint>
#include <mutex>

namespace blurayfs {

struct ReadAheadRange {
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
};

class ReadAhead {
 public:
  static constexpr std::uint64_t kInitialWindow = std::uint64_t{256} * 1024;
  static constexpr std::uint64_t kMaxWindow = std::uint64_t{4} * 1024 * 1024;

  [[nodiscard]] ReadAheadRange on_read(std::uint64_t offset, std::uint64_t length);

 private:
  [[nodiscard]] bool follows(std::uint64_t offset) const noexcept;

  std::mutex mutex_;
  bool seen_ = false;
  std::uint64_t last_end_ = 0;
  std::uint64_t window_ = 0;
  std::uint64_t ahead_until_ = 0;
};

}  // namespace blurayfs

#endif  // BLURAYFS_FS_READ_AHEAD_HPP
