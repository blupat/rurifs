#ifndef RURIFS_FUSE_MOUNT_JOURNAL_HPP
#define RURIFS_FUSE_MOUNT_JOURNAL_HPP

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/device/media_probe.hpp"
#include "rurifs/fs/journal_recovery.hpp"
#include "rurifs/fs/journal_replayer.hpp"
#include "rurifs/fs/journal_store.hpp"
#include "rurifs/fuse/mount_lifecycle.hpp"
#include "rurifs/fuse/mount_options.hpp"
#include "rurifs/udf/journal_key.hpp"

namespace rurifs {

// 置き場所を用意したジャーナルと、残っていたものを当てた結果
struct PreparedJournal {
  std::unique_ptr<FileCalls> calls;
  std::unique_ptr<JournalStore> store;
  std::optional<JournalKey> key;
  RecoveryResult recovered;
};

// ボリュームを読む前に行った照合の結果
struct JournalAttempt {
  std::optional<PreparedJournal> journal;  // 残っていたジャーナルを開いたとき
  std::optional<MetadataEntries> entries;  // partition の参照番号を使う
  std::optional<Error> failure;            // 当てられない理由
  bool is_used_elsewhere = false;          // 別のマウントが使っている
};

[[nodiscard]] JournalAttempt recover_leftover_journal(std::unique_ptr<FileCalls> calls,
                                                      DeviceIoLock& lock, const MediaInfo& media,
                                                      const RecordedRangeMap& range,
                                                      const MountOptions& opts, Logger& logger);
[[nodiscard]] Result<std::optional<PreparedJournal>> settle_journal(
    JournalAttempt attempt, DeviceIoLock& lock, const MountOptions& opts,
    const VolumeLayout& layout, bool is_using_mirror, Logger& logger);
[[nodiscard]] bool has_journal_to_apply(const JournalAttempt& attempt, const MountOptions& opts,
                                        DeviceIoLock& lock, const VolumeLayout& layout,
                                        bool is_using_mirror, Logger& logger);
void warn_leftover_journal(const MountOptions& opts, DeviceIoLock& lock, const VolumeLayout& layout,
                           bool is_using_mirror, Logger& logger);
void attach_journal_to(FileSystemHandle& handle, PreparedJournal prepared,
                       const BlockCandidates& unreferenced, std::uint32_t integrity_type,
                       Logger& logger);
[[nodiscard]] Result<void> start_journal(FileSystemHandle& handle, const ReplayOutcome& replayed,
                                         const MountOptions& opts, Logger& logger);
[[nodiscard]] Error journal_not_applied(const std::string& directory, const std::string& reason);
[[nodiscard]] Error disc_not_recovered(const std::string& directory, const std::string& reason);

}  // namespace rurifs

#endif  // RURIFS_FUSE_MOUNT_JOURNAL_HPP
