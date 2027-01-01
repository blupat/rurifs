#ifndef RURIFS_DUMP_JOURNAL_REPORT_HPP
#define RURIFS_DUMP_JOURNAL_REPORT_HPP

#include <optional>
#include <ostream>
#include <string>
#include <string_view>

#include "rurifs/common/types.hpp"
#include "rurifs/dump/reporter.hpp"

namespace rurifs {

// ジャーナルのディレクトリ名（識別鍵の 16 進 32 文字。`.rejected-` 以降は見ない）から識別鍵を得る
[[nodiscard]] std::optional<JournalKey> journal_key_of_directory(std::string_view name);

// ジャーナルのディレクトリのレコードの一覧を出す。終了ステータスを返す
[[nodiscard]] int report_journal(const std::string& directory, Format format, std::ostream& out,
                                 std::ostream& err);

}  // namespace rurifs

#endif  // RURIFS_DUMP_JOURNAL_REPORT_HPP
