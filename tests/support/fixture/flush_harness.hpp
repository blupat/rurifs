#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_FLUSH_HARNESS_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_FLUSH_HARNESS_HPP

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/block/block_cache.hpp"
#include "rurifs/block/read_order.hpp"
#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/writable_volume.hpp"

// フォーマットしてファイルを置いた仮想 BD-RE の上に、書き出しまでの部品を組み立てる支援コード。
// 書き出しと、書き出しを使うハンドラのテストが使う。

namespace rurifs::fixture {

inline constexpr std::uint8_t kWrite12 = 0xAA;
inline constexpr Ino kFileIno = kFileUniqueId + 2;

inline void no_sleep(std::chrono::milliseconds /*duration*/) {}

inline std::vector<std::byte> pattern_of(std::size_t length, std::uint8_t seed) {
  std::vector<std::byte> data(length);
  for (std::size_t index = 0; index < length; ++index) {
    data[index] = static_cast<std::byte>(((index * 13) + seed) & 0xFFU);
  }
  return data;
}

// 応答は書き出しのスレッドから来るので、テストのスレッドはロックを通して待つ。
class ReplyProbe {
 public:
  // 受け口は probe より短く生きる必要がある。
  [[nodiscard]] std::unique_ptr<ThrottledReply> make() { return std::make_unique<Reply>(*this); }

  // timeout のうちに応答されたか。
  [[nodiscard]] bool wait_for(std::chrono::milliseconds timeout) {
    std::unique_lock guard(mutex_);
    return changed_.wait_for(guard, timeout, [this] { return replies_ != 0; });
  }

  // timeout のうちに断られたか。
  [[nodiscard]] bool is_refused_in(std::chrono::milliseconds timeout) {
    std::unique_lock guard(mutex_);
    return changed_.wait_for(guard, timeout, [this] { return refusals_ != 0; });
  }

  [[nodiscard]] std::size_t count() {
    const std::scoped_lock guard(mutex_);
    return replies_;
  }

 private:
  class Reply final : public ThrottledReply {
   public:
    explicit Reply(ReplyProbe& probe) : probe_(probe) {}
    void complete() override {
      // 待つ側は応答を見たらすぐに probe を壊してよいので、ロックを持ったまま知らせる。
      const std::scoped_lock guard(probe_.mutex_);
      ++probe_.replies_;
      probe_.changed_.notify_all();
    }
    void refuse() override {
      const std::scoped_lock guard(probe_.mutex_);
      ++probe_.refusals_;
      probe_.changed_.notify_all();
    }

   private:
    ReplyProbe& probe_;
  };

  std::mutex mutex_;
  std::condition_variable changed_;
  std::size_t replies_ = 0;
  std::size_t refusals_ = 0;
};

// 書き出しが終わるのに十分な長さにする。
inline constexpr std::chrono::milliseconds kReplyTimeout{60000};

// 書き出しを、dirty か記録していない編集がある限りすぐに行う設定（flush_interval 0）。
inline Flusher::Config eager(Flusher::Config config = Flusher::Config{}) {
  config.flush_interval = std::chrono::seconds{0};
  return config;
}

// ERROR のログの行を数える。失敗を、処理の速さによらず見逃さずに待つのに使う。
class ErrorCountingSink final : public Sink {
 public:
  explicit ErrorCountingSink(std::atomic<int>& errors) : errors_(errors) {}

  void write(LogLevel level, std::string_view /*message*/) override {
    if (level == LogLevel::kError) {
      ++errors_;
    }
  }

 private:
  std::atomic<int>& errors_;
};

// フォーマットして木を置いたボリュームに、書き出しまでの部品を組み立てたもの。
struct Harness {
  explicit Harness(WritableVolume& target, MountedVolume mounted,
                   Flusher::Config config = Flusher::Config{},
                   std::uint64_t next_unique_id = kNextUniqueId)
      : volume(target),
        source(std::make_shared<const MetadataTree>(std::move(mounted.tree))),
        committer(*commit_targets_of(mounted.layout, kDataStartBlock),
                  std::move(*mounted.free_space), target.logger(), DataWriteMode::kVerified, 0),
        writer(source, committer, target.lock(), next_unique_id),
        reader(statistics, target.logger(), RetryingBlockReader::Config{}, no_sleep),
        cache(target.lock(), reader, statistics,
              BlockCache::Config{.limit_bytes = std::size_t{32} * 1024 * 1024,
                                 .medium_blocks = kRoomyDiscBlocks,
                                 .before_device_read = &BlockCache::no_barrier}),
        mapper(mounted.layout.partitions),
        space(dirty, source, committer, config.max_extents, config.packs_tails),
        fs(source, cache, order, mapper, dirty, AttrPolicy{}, 0, config.max_extents),
        flusher(fs, dirty, source, cache, order, target.lock(), writer, committer, space,
                statistics, target.logger(), config) {
    fs.set_space(&space);
  }

  [[nodiscard]] bool wrote(std::uint64_t offset, const std::vector<std::byte>& data) {
    const Result<FileSystem::WriteOutcome> written = fs.write_file(kFileIno, offset, data);
    return written.value_or_null() != nullptr;
  }

  [[nodiscard]] std::vector<std::byte> read(std::uint64_t offset, std::size_t length) {
    std::vector<std::byte> out(length);
    const Result<std::size_t> read = fs.read_file(kFileIno, offset, out);
    const std::size_t* filled = read.value_or_null();
    out.resize(filled == nullptr ? 0 : *filled);
    return out;
  }

  // flush_interval 0 で start() した書き出しが、dirty も記録していない編集も残さず、ラウンドを
  // 始めなくなるまで待つ。kReplyTimeout のうちにそうなったか。
  [[nodiscard]] bool flushed() {
    const auto deadline = std::chrono::steady_clock::now() + kReplyTimeout;
    std::uint64_t seen = statistics.snapshot().flush_rounds_started;
    while (std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds{20});
      const std::uint64_t started = statistics.snapshot().flush_rounds_started;
      if (started == seen && is_idle()) {
        return true;
      }
      seen = started;
    }
    return false;
  }

  // wrote() は書き出しに知らせないので、書き込みと同じく書き出しのスレッドを起こす。
  void wake() { flusher.on_written(DirtyLayer::WriteEffect{.starts_dirty = true}); }

  [[nodiscard]] bool is_idle() {
    if (dirty.total_bytes() != 0) {
      return false;
    }
    const EditGuard edits = writer.hold_edits();
    return writer.unrecorded_inos(edits).empty();
  }

  [[nodiscard]] const std::vector<FileExtent>* extents() const {
    return std::get_if<std::vector<FileExtent>>(&source.acquire().node(kFileIno)->content());
  }

  WritableVolume& volume;
  SnapshotSource source;
  MetadataCommitter committer;
  TreeWriter writer;
  Statistics statistics;
  RetryingBlockReader reader;
  BlockCache cache;
  ReadOrder order;
  PartitionMapper mapper;
  DirtyLayer dirty;
  SpaceAccount space;
  FileSystem fs;
  Flusher flusher;
};

// 書き出しのラウンドを、データを書く段か記録する段で Turn を待たせて止める。
class StageHold {
 public:
  explicit StageHold(Harness& harness) : StageHold(harness.order) {}
  explicit StageHold(ReadOrder& order) : order_(order), held_(std::make_unique<HeldTurn>(order_)) {
    held_->turn.wait();
  }

  // 書き出しがデータを書く段の Turn を待つまで待つ。
  void until_data_stage() {
    while (order_.active() < 2U) {
      std::this_thread::yield();
    }
  }

  // データを書かせ、データの SYNCHRONIZE CACHE を行わせて、書き出しが記録する段の Turn を
  // 待つまで待つ。
  void until_record_stage() {
    pass_stage();
    until_next_stage();
  }

  // 待っている段を行わせて、書き出しが次の段（次のラウンドの段のこともある）の Turn
  // を待つまで待つ。
  void until_next_stage() {
    pass_stage();
    until_data_stage();
  }

  // 書き出しが待っている段を行わせ、次の Turn を取る。書き出しが次の段を待つかは見ない。
  void pass_stage() {
    until_data_stage();
    auto next = std::make_unique<HeldTurn>(order_);
    held_.reset();
    next->turn.wait();
    held_ = std::move(next);
  }

 private:
  struct HeldTurn {
    explicit HeldTurn(ReadOrder& order) : turn(order.begin()) {}
    ReadOrder::Turn turn;
  };

  ReadOrder& order_;
  std::unique_ptr<HeldTurn> held_;
};

inline std::optional<MountedVolume> prepared(WritableVolume& volume) {
  if (!volume.format() || !volume.populate()) {
    return std::nullopt;
  }
  return volume.mount();
}

// ルートの file を、隠しのファイルとして読み取ったときと同じ形にして公開する。
inline void hide_file(Harness& harness) {
  const Snapshot snap = harness.source.acquire();
  const Node& root = *snap.root();
  std::vector<DirEntry> children(root.children().begin(), root.children().end());
  std::ranges::find(children, kFileIno, &DirEntry::ino)->hidden = true;
  const Node& file = *snap.node(kFileIno);
  InodeAttr attr = file.attr();
  attr.is_hidden = true;
  const std::array<std::shared_ptr<const Node>, 2> replaced{
      std::make_shared<const Node>(root.attr(), std::move(children), root.content(),
                                   root.covered_length(), root.has_named_streams(), nullptr,
                                   root.icb()),
      std::make_shared<const Node>(attr, std::vector<DirEntry>{}, file.content(),
                                   file.covered_length(), file.has_named_streams(), nullptr,
                                   file.icb())};
  harness.source.publish(
      std::make_shared<const MetadataTree>(snap.version()->with_nodes(replaced)));
}

inline InjectionRule fail_writes(std::uint32_t fire_count) {
  return InjectionRule{.opcode = kWrite12,
                       .lba = std::nullopt,
                       .skip_count = 0,
                       .fire_count = fire_count,
                       .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}};
}

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_FLUSH_HARNESS_HPP
