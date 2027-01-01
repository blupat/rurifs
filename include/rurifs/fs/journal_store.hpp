#ifndef RURIFS_FS_JOURNAL_STORE_HPP
#define RURIFS_FS_JOURNAL_STORE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/fs/journal_format.hpp"

namespace rurifs {

inline constexpr std::uint64_t kSegmentLimitBytes = std::uint64_t{64} * 1024 * 1024;

// 同期する .seg とディレクトリ。書き手のロックの中で写し取り、ロックの外で同期する
struct SyncPlan {
  std::vector<int> segments;     // fdatasync する .seg
  std::vector<int> closing;      // 同期の後に閉じる .seg（追記先でなくなったもの）
  bool syncs_directory = false;  // .seg を作ったのでディレクトリも同期する
};

class JournalStore {
 public:
  JournalStore(FileCalls& calls, Logger& logger, std::string root, std::uint64_t limit_bytes,
               std::uint64_t segment_bytes = kSegmentLimitBytes) noexcept;
  JournalStore(const JournalStore&) = delete;
  JournalStore& operator=(const JournalStore&) = delete;
  ~JournalStore();

  [[nodiscard]] Result<void> prepare_root();
  [[nodiscard]] bool has_any_journal();
  [[nodiscard]] bool has_journal(const JournalKey& key);
  [[nodiscard]] Result<void> open(const JournalKey& key, bool create);
  void open_for_reading(std::string directory, const JournalKey& key);
  [[nodiscard]] Result<std::vector<std::vector<std::byte>>> read_log(JournalLog log);
  [[nodiscard]] Result<bool> start_log(JournalLog kind, std::uint64_t first_sequence);
  [[nodiscard]] Result<bool> append(JournalLog kind,
                                    std::span<const std::span<const std::byte>> pieces,
                                    std::uint64_t sequence, bool rotates = true);
  [[nodiscard]] SyncPlan prepare_sync(JournalLog kind);
  [[nodiscard]] Result<void> run_sync(const SyncPlan& plan);
  [[nodiscard]] Result<void> sync(JournalLog kind);
  [[nodiscard]] bool is_open() const noexcept;
  [[nodiscard]] std::vector<std::uint32_t> segments(JournalLog log) const;
  [[nodiscard]] Result<void> remove_segments_before(JournalLog kind, std::uint32_t number);
  [[nodiscard]] std::uint32_t current_segment(JournalLog log) const noexcept;
  [[nodiscard]] bool is_used_elsewhere() const noexcept;
  [[nodiscard]] Result<std::string> reject(const JournalKey& key);
  [[nodiscard]] Result<std::string> keep_copy();
  [[nodiscard]] Result<void> remove();
  void close() noexcept;
  [[nodiscard]] const std::string& directory() const noexcept;

 private:
  struct Log {
    int fd = -1;
    std::uint32_t number = 0;              // 今追記している .seg の番号（無ければ 0）
    std::uint64_t written = 0;             // 今の .seg の大きさ
    std::vector<std::uint32_t> numbers;    // ある .seg の番号（昇順）
    std::vector<int> unsynced;             // 前回の同期の後に書いた .seg（閉じていないもの）
    std::map<std::uint32_t, int> retired;  // 追記先でなくなり、次の同期が閉じる .seg（番号から）
    bool is_directory_dirty = false;       // 前回の同期の後に .seg を作った
  };

  [[nodiscard]] Log& log_of(JournalLog log) noexcept;
  [[nodiscard]] std::string segment_path(JournalLog log, std::uint32_t number) const;
  [[nodiscard]] Result<void> make_directories(const std::string& path);
  [[nodiscard]] Result<void> check_root(const FileStatus& status);
  void warn(const std::string& message);
  void scan_segments();
  [[nodiscard]] Result<void> open_segment(JournalLog kind, std::uint32_t number,
                                          std::uint64_t first_sequence);
  [[nodiscard]] Result<bool> make_room();
  struct Usage {
    std::uint64_t bytes = 0;
    std::int64_t newest = 0;  // 中のファイルの最も新しい更新時刻（ナノ秒）
  };
  [[nodiscard]] Usage directory_usage(const std::string& path);
  [[nodiscard]] std::uint64_t total_bytes();
  [[nodiscard]] bool is_unused(const std::string& path);
  [[nodiscard]] Result<void> remove_tree(const std::string& path);
  [[nodiscard]] std::vector<std::string> entries_of(const std::string& path);
  [[nodiscard]] Result<std::vector<std::byte>> read_file(const std::string& path);
  [[nodiscard]] Result<void> write_all(int fd, std::span<const std::span<const std::byte>> pieces);
  [[nodiscard]] Error host_error(const std::string& what) const;
  void close_log(Log& log) noexcept;
  void close_removed(Log& log, std::uint32_t number) noexcept;

  FileCalls& calls_;
  Logger& logger_;
  std::string root_;
  std::uint64_t limit_bytes_;
  std::uint64_t segment_bytes_;
  std::string directory_;
  JournalKey key_{};
  int lock_fd_ = -1;
  bool is_used_elsewhere_ = false;
  std::array<Log, 2> logs_;
};

}  // namespace rurifs

#endif  // RURIFS_FS_JOURNAL_STORE_HPP
