#ifndef BLURAYFS_FUSE_MOUNT_LIFECYCLE_HPP
#define BLURAYFS_FUSE_MOUNT_LIFECYCLE_HPP

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/device/device_io_lock.hpp"
#include "blurayfs/device/optical_device.hpp"
#include "blurayfs/device/system_calls.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/fuse/mount_options.hpp"
#include "blurayfs/udf/partition_mapper.hpp"

namespace blurayfs {

enum class MountState : std::uint8_t {
  kInitial,
  kAcquired,
  kProbed,
  kStopped,
};

struct FileSystemHandle {
  std::unique_ptr<OpticalDevice> device;
  std::unique_ptr<DeviceIoLock> lock;
  std::unique_ptr<SnapshotSource> tree_source;
  PartitionMapper partitions;
  std::uint64_t medium_blocks;
  std::uint64_t drive_free_blocks;
};

class KernelCacheNotifier {
 public:
  virtual ~KernelCacheNotifier() = default;

  virtual void invalidate_inode(Ino ino) = 0;
};

class MountLifecycle {
 public:
  explicit MountLifecycle(SystemCalls& calls) noexcept;

  MountLifecycle(const MountLifecycle&) = delete;
  MountLifecycle& operator=(const MountLifecycle&) = delete;

  [[nodiscard]] Result<FileSystemHandle> startup(const MountOptions& opts, Statistics& statistics,
                                                 Logger& logger, ParseFailureLog& failures);

  void watch_medium(FileSystemHandle& handle, KernelCacheNotifier& notifier);

  void shutdown(FileSystemHandle& handle, const MountOptions& opts, Logger& logger);

  [[nodiscard]] MountState state() const noexcept;

 private:
  SystemCalls& calls_;
  std::atomic<MountState> state_{MountState::kInitial};
  std::jthread watcher_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_FUSE_MOUNT_LIFECYCLE_HPP
