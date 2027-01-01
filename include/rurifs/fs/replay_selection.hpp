#ifndef RURIFS_FS_REPLAY_SELECTION_HPP
#define RURIFS_FS_REPLAY_SELECTION_HPP

#include <cstdint>
#include <map>
#include <set>
#include <vector>

#include "rurifs/fs/extent_edit.hpp"
#include "rurifs/fs/journal_format.hpp"

namespace rurifs {

// 変更のログのレコードから、RAM に戻すものを書かれた順に選ぶ。印と、ディスクに記録済みの
// ものを除く
[[nodiscard]] std::vector<Sequenced<ChangeRecord>> select_replayed(
    std::vector<Sequenced<ChangeRecord>> records);

// 後のレコードで除かれるファイルと、ファイルごとの、後のレコードで置き換わるか捨てられる範囲。
// レコードを後ろから順に渡す
class ReplacedParts {
 public:
  void add(const ChangeRecord& record);
  // 後のレコードでファイルが除かれるか
  [[nodiscard]] bool removes(Ino ino) const;
  // 書いた範囲のうち、後のレコードの後にも残る部分
  [[nodiscard]] std::vector<ByteRange> remaining_of(const DataRecord& record) const;

 private:
  void add_range(Ino ino, std::uint64_t begin, std::uint64_t end);

  std::set<Ino> removed_;
  std::map<Ino, std::map<std::uint64_t, std::uint64_t>> ranges_;  // 先頭から終わり。重ならない
};

}  // namespace rurifs

#endif  // RURIFS_FS_REPLAY_SELECTION_HPP
