#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_RECORDING_JOURNAL_SINK_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_RECORDING_JOURNAL_SINK_HPP

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <variant>
#include <vector>

#include "rurifs/fs/journal_sink.hpp"

namespace rurifs::fixture {

// 受け取ったレコードを順に残す JournalSink。書き込まれたデータも DataRecord として残す
class RecordingJournalSink final : public JournalSink {
 public:
  void on_write(Ino ino, std::uint64_t offset, std::span<const std::byte> data) override {
    const std::scoped_lock held(lock_);
    records_.emplace_back(
        DataRecord{.ino = ino, .offset = offset, .bytes = {data.begin(), data.end()}});
  }
  void on_change(const ChangeRecord& record) override {
    const std::scoped_lock held(lock_);
    records_.push_back(record);
  }

  [[nodiscard]] std::vector<ChangeRecord> records() const {
    const std::scoped_lock held(lock_);
    return records_;
  }

  // 種類が `Record` のレコードだけを順に返す
  template <typename Record>
  [[nodiscard]] std::vector<Record> of() const {
    std::vector<Record> found;
    for (const ChangeRecord& record : records()) {
      if (const auto* value = std::get_if<Record>(&record)) {
        found.push_back(*value);
      }
    }
    return found;
  }

 private:
  mutable std::mutex lock_;
  std::vector<ChangeRecord> records_;
};

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_RECORDING_JOURNAL_SINK_HPP
