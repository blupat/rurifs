#ifndef RURIFS_FS_DIRTY_LAYER_HPP
#define RURIFS_FS_DIRTY_LAYER_HPP

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/extent_edit.hpp"
#include "rurifs/fs/journal_sink.hpp"
#include "rurifs/fs/metadata_tree.hpp"

namespace rurifs {

class DirtyLayer {
 public:
  using Clock = std::chrono::steady_clock;

  // 写し取った 1 区間
  struct Piece {
    std::uint64_t offset = 0;
    std::vector<std::byte> bytes;
  };

  // 要求範囲に重なる区間（昇順・重ならない）と、そのファイルの dirty 範囲の末尾（無ければ 0）と、
  // 区間を写し取ったのと同じロックの中で取ったスナップショット
  struct View {
    std::vector<Piece> pieces;
    std::uint64_t end = 0;
    std::uint64_t layout = 0;
    Snapshot snapshot;
  };

  // edit() が区間に行う手順 1 つ。kDiscard は [first, first + second) を捨て、kZero は
  // [first, second) にゼロを載せ、kFill は first から content を区間の無い部分にだけ載せる
  struct DirtyStep {
    enum class Kind : std::uint8_t { kDiscard, kZero, kFill };
    Kind kind = Kind::kDiscard;
    std::uint64_t first = 0;
    std::uint64_t second = 0;
    std::vector<std::byte> content;
  };

  // dirty 範囲の末尾と、同じロックの中で取ったスナップショット
  struct End {
    std::uint64_t end = 0;
    Snapshot snapshot;
  };

  struct Ranges {
    std::vector<ByteRange> ranges;
    std::vector<std::uint64_t> covering;
    std::uint64_t end = 0;
    std::uint64_t layout = 0;
    Snapshot snapshot;
  };

  struct Next {
    std::uint64_t begin = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t stop = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t end = 0;
    Snapshot snapshot;
  };

  // 書き込み 1 回の結果
  struct WriteEffect {
    bool starts_dirty = false;
  };

  // dirty を持つファイル 1 つ
  struct DirtyFile {
    Ino ino = 0;
    std::uint64_t bytes = 0;
    Clock::time_point since;
  };

  void set_journal(JournalSink* journal) noexcept;
  [[nodiscard]] WriteEffect write(Ino ino, std::uint64_t offset, std::span<const std::byte> data);
  [[nodiscard]] View collect(Ino ino, std::uint64_t offset, std::uint64_t size,
                             const SnapshotSource& source) const;
  [[nodiscard]] End end_of(Ino ino, const SnapshotSource& source) const;
  [[nodiscard]] Ranges ranges_of(Ino ino, const SnapshotSource& source) const;
  // 写した区間に手順を当てた結果。公開する前の編集を数えるのに使う
  [[nodiscard]] static Ranges apply_steps(Ranges ranges, std::span<const DirtyStep> steps);
  [[nodiscard]] Next next_range(Ino ino, std::uint64_t offset, const SnapshotSource& source) const;
  void forget(Ino ino, std::uint64_t offset, std::span<const std::byte> flushed,
              Clock::time_point flushed_since, std::uint64_t layout);
  void mark_modified(Ino ino, FileTime time);
  [[nodiscard]] std::optional<FileTime> modified_of(Ino ino) const;
  void edit(Ino ino, std::span<const DirtyStep> steps, SnapshotSource& source,
            std::shared_ptr<const MetadataTree> next, std::optional<FileTime> taken,
            const ChangeRecord* record = nullptr);
  [[nodiscard]] std::uint64_t layout_of(Ino ino) const;
  [[nodiscard]] std::uint64_t total_bytes() const noexcept;
  [[nodiscard]] std::uint64_t touched_ecc_blocks() const noexcept;
  [[nodiscard]] std::vector<DirtyFile> dirty_files() const;
  // 最も古い dirty データの時刻。dirty が無ければ値が無い
  [[nodiscard]] std::optional<Clock::time_point> since_of(Ino ino) const;

 private:
  // 1 ファイルの dirty 範囲。lock が inode 単位のデータロック（PRD F-20 の順位 2）
  struct File {
    mutable std::mutex lock;
    std::map<std::uint64_t, std::vector<std::byte>> ranges;
    std::uint64_t bytes = 0;
    std::map<std::uint64_t, Clock::time_point> dirtied_at;
    std::optional<FileTime> modified;
    std::uint64_t layout = 0;
    std::set<std::uint64_t> covering;
  };

  [[nodiscard]] File* find(Ino ino) const;
  [[nodiscard]] File& find_or_add(Ino ino);
  [[nodiscard]] static std::uint64_t overlay(File& file, std::uint64_t offset,
                                             std::span<const std::byte> data);
  [[nodiscard]] static std::uint64_t drop_equal(File& file, std::uint64_t offset,
                                                std::span<const std::byte> flushed);
  [[nodiscard]] static std::uint64_t keep_differing(File& file, std::uint64_t start,
                                                    const std::vector<std::byte>& bytes,
                                                    std::uint64_t offset,
                                                    std::span<const std::byte> flushed);
  [[nodiscard]] static bool overlaps(const File& file, std::uint64_t block);
  [[nodiscard]] static std::uint64_t end_of(const File& file);
  static void cover(File& file, std::uint64_t begin, std::uint64_t end);
  void put(File& file, std::uint64_t offset, std::span<const std::byte> data);
  void apply(File& file, const DirtyStep& step);
  void discard(File& file, std::uint64_t offset, std::uint64_t length);
  void fill(File& file, std::uint64_t offset, std::span<const std::byte> content);
  static void split_at(File& file, std::uint64_t offset);
  void redate(File& file);

  mutable std::mutex files_lock_;  // dirty ブロックマップのロック（PRD F-20 の順位 3）
  std::unordered_map<Ino, std::unique_ptr<File>> files_;
  std::atomic<std::uint64_t> total_bytes_{0};
  std::atomic<std::uint64_t> touched_ecc_blocks_{0};
  JournalSink* journal_ = nullptr;  // 変更のログ（無ければ書かない）。要求を受ける前に入れる
};

}  // namespace rurifs

#endif  // RURIFS_FS_DIRTY_LAYER_HPP
