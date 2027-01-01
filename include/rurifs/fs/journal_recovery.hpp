#ifndef RURIFS_FS_JOURNAL_RECOVERY_HPP
#define RURIFS_FS_JOURNAL_RECOVERY_HPP

#include <cstdint>
#include <optional>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/fs/disc_state.hpp"
#include "rurifs/fs/journal_format.hpp"
#include "rurifs/fs/journal_store.hpp"

namespace rurifs {

struct RecoveryResult {
  std::vector<Sequenced<ChangeRecord>> changes;  // 当てる変更のログのレコード
  bool had_leftover = false;                     // 識別鍵のジャーナルが残っていた
  bool is_rejected = false;                      // ディスクが書き換えられていたので当てない
  std::uint64_t next_sequence = 1;               // 変更のログの次の通し番号
  BlockCandidates candidates;                    // 空きに戻す候補（BD-RE）
  std::vector<OverwriteImage> images;     // 途中のメタデータの上書きのレコードの中身（書いた順）
  std::optional<StateRecord> disc_state;  // 当てるときの、続けて使うディスクの状態
};

[[nodiscard]] Result<RecoveryResult> recover_journal(JournalStore& store, const JournalKey& key,
                                                     DeviceSession& session,
                                                     std::optional<std::uint64_t> recorded_blocks,
                                                     Logger& logger);

}  // namespace rurifs

#endif  // RURIFS_FS_JOURNAL_RECOVERY_HPP
