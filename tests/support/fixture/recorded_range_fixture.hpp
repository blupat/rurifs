#ifndef BLURAYFS_TESTS_SUPPORT_FIXTURE_RECORDED_RANGE_FIXTURE_HPP
#define BLURAYFS_TESTS_SUPPORT_FIXTURE_RECORDED_RANGE_FIXTURE_HPP

#include <cstddef>
#include <vector>

#include "blurayfs/block/recorded_range_map.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/device/device_io_lock.hpp"
#include "blurayfs/device/image_optical_device.hpp"
#include "blurayfs/device/media_info.hpp"

namespace blurayfs::test {

// 記録済み範囲の終わりが `recorded_end` の地図を作る。全域が記録済みの媒体として作り、
// 総ブロック数を終わりにするため、装置へのコマンドは発行しない。
class RecordedRangeFixture {
 public:
  explicit RecordedRangeFixture(Lba recorded_end)
      : device_(std::vector<std::byte>(kLogicalBlockSize, std::byte{0})),
        lock_(device_, statistics_, logger_),
        range_(MediaInfo{.type = MediaType::kBdRe,
                         .status = DiscStatus::kFinalized,
                         .total_blocks = recorded_end,
                         .sequential_without_pow = false}) {
    DeviceSession session = lock_.begin_session("recorded-range");
    static_cast<void>(range_.refresh(session));
  }

  [[nodiscard]] const RecordedRangeMap& range() const noexcept { return range_; }

 private:
  ImageOpticalDevice device_;
  Statistics statistics_;
  Logger logger_;
  DeviceIoLock lock_;
  RecordedRangeMap range_;
};

}  // namespace blurayfs::test

#endif  // BLURAYFS_TESTS_SUPPORT_FIXTURE_RECORDED_RANGE_FIXTURE_HPP
