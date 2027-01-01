#ifndef RURIFS_FS_JOURNAL_SINK_HPP
#define RURIFS_FS_JOURNAL_SINK_HPP

#include <cstddef>
#include <cstdint>
#include <span>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/journal_format.hpp"

namespace rurifs {

// 変更を RAM に載せる部品が、変更のログにレコードを書かせる相手。
// 呼ぶ側は、変更を RAM に載せるのと同じロックの中で呼ぶ
class JournalSink {
 public:
  JournalSink() = default;
  JournalSink(const JournalSink&) = delete;
  JournalSink& operator=(const JournalSink&) = delete;
  JournalSink(JournalSink&&) = delete;
  JournalSink& operator=(JournalSink&&) = delete;
  virtual ~JournalSink() = default;

  virtual void on_write(Ino ino, std::uint64_t offset, std::span<const std::byte> data) = 0;
  virtual void on_change(const ChangeRecord& record) = 0;
};

}  // namespace rurifs

#endif  // RURIFS_FS_JOURNAL_SINK_HPP
