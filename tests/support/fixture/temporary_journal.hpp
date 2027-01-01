#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_TEMPORARY_JOURNAL_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_TEMPORARY_JOURNAL_HPP

#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "rurifs/common/logger.hpp"
#include "rurifs/fs/journal_store.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "support/fixture/faulty_file_calls.hpp"

namespace rurifs::fixture {

// 一時ディレクトリに置いたジャーナル。`.seg` は 256 バイトで次へ移る
struct TemporaryJournal {
  TemporaryJournal() : root(make_root()), store(calls, logger, root, std::uint64_t{1} << 40U, 256) {
    key.fill(std::byte{0x3C});
    static_cast<void>(store.prepare_root());
  }
  TemporaryJournal(const TemporaryJournal&) = delete;
  TemporaryJournal& operator=(const TemporaryJournal&) = delete;
  TemporaryJournal(TemporaryJournal&&) = delete;
  TemporaryJournal& operator=(TemporaryJournal&&) = delete;
  ~TemporaryJournal() {
    store.close();
    std::filesystem::remove_all(std::filesystem::path(root).parent_path());
  }

  static std::string make_root() {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-flusher-journal-XXXXXX").string();
    if (::mkdtemp(pattern.data()) == nullptr) {
      return {};
    }
    return pattern + "/rurifs";
  }

  [[nodiscard]] std::size_t change_segments() const {
    std::size_t count = 0;
    for (const auto& entry :
         std::filesystem::directory_iterator(std::filesystem::path(root) / journal_key_name(key))) {
      count += entry.path().filename().string().starts_with("changes-") ? 1U : 0U;
    }
    return count;
  }

  FaultyFileCalls calls;
  Logger logger;
  std::string root;
  JournalStore store;
  JournalKey key{};
};

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_TEMPORARY_JOURNAL_HPP
