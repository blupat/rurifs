#ifndef RURIFS_UDF_OVERWRITE_OBSERVER_HPP
#define RURIFS_UDF_OVERWRITE_OBSERVER_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "rurifs/common/types.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"

namespace rurifs {

struct EccImage {
  Lba lba = 0;
  std::span<const std::byte> bytes;
};

class OverwriteObserver {
 public:
  OverwriteObserver() = default;
  OverwriteObserver(const OverwriteObserver&) = delete;
  OverwriteObserver& operator=(const OverwriteObserver&) = delete;
  virtual ~OverwriteObserver() = default;

  virtual void before_overwrite(std::span<const EccImage> images) = 0;
  virtual void before_reclaimable(const BlockCandidates& added) = 0;
  virtual void after_commit(std::optional<std::uint64_t> recorded_blocks,
                            const BlockCandidates& remaining) = 0;
  virtual void after_incomplete_commit() = 0;
  virtual void after_recovery(const BlockCandidates& remaining) = 0;
  // before_overwrite() の中身をホストのストレージに書けるか。デバイス I/O ロック無しで呼んでよい
  [[nodiscard]] virtual bool is_recording_overwrites() const noexcept = 0;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_OVERWRITE_OBSERVER_HPP
