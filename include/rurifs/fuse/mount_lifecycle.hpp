#ifndef RURIFS_FUSE_MOUNT_LIFECYCLE_HPP
#define RURIFS_FUSE_MOUNT_LIFECYCLE_HPP

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/journal_format.hpp"
#include "rurifs/fs/journal_store.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/fuse/mount_options.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/partition_mapper.hpp"

namespace rurifs {

class Flusher;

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
  bool is_writable;
  std::unique_ptr<MetadataCommitter> metadata_committer;
  std::unique_ptr<TreeWriter> tree_writer;
  // F-30。読み書きできるマウントでジャーナルを使えるときだけ journal がある
  std::unique_ptr<FileCalls> file_calls;
  std::unique_ptr<JournalStore> journal_store;
  std::unique_ptr<Journal> journal;
  std::vector<Sequenced<ChangeRecord>> replay;  // 当てる変更のログのレコード
  std::optional<JournalKey> journal_key;
  bool continues_journal = false;           // 残っていたジャーナルに続けて書くか
  std::uint64_t next_sequence = 1;          // 変更のログの次の通し番号
  std::vector<DirectoryName> second_names;  // 変更を当てた後に、解消したかを調べる名前
};

class KernelCacheNotifier {
 public:
  virtual ~KernelCacheNotifier() = default;

  virtual void invalidate_inode(Ino ino) = 0;
};

[[nodiscard]] std::int16_t standard_utc_offset_minutes();

[[nodiscard]] DataWriteMode data_write_mode_of(const MountOptions& opts, const WriteFeatures& drive,
                                               MediaType media);

class MountLifecycle {
 public:
  explicit MountLifecycle(DeviceOpener& opener) noexcept;

  MountLifecycle(const MountLifecycle&) = delete;
  MountLifecycle& operator=(const MountLifecycle&) = delete;

  [[nodiscard]] Result<FileSystemHandle> startup(const MountOptions& opts, Statistics& statistics,
                                                 Logger& logger, ParseFailureLog& failures);

  void watch_medium(FileSystemHandle& handle, KernelCacheNotifier& notifier);

  // flusher は読み書きできるマウントのときだけ渡す。書き出しに成功したか（無ければ true）を返す
  [[nodiscard]] bool shutdown(FileSystemHandle& handle, const MountOptions& opts, Logger& logger,
                              Flusher* flusher);

  [[nodiscard]] MountState state() const noexcept;

 private:
  DeviceOpener& opener_;
  std::atomic<MountState> state_{MountState::kInitial};
  std::jthread watcher_;
};

}  // namespace rurifs

#endif  // RURIFS_FUSE_MOUNT_LIFECYCLE_HPP
