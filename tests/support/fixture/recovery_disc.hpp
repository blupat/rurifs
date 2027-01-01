#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_RECOVERY_DISC_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_RECOVERY_DISC_HPP

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/journal_replayer.hpp"
#include "rurifs/fuse/mount_journal.hpp"
#include "rurifs/fuse/mount_lifecycle.hpp"
#include "rurifs/fuse/mount_options.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"
#include "support/fixture/writable_volume.hpp"

// 記録や復旧の途中で止めたディスクをマウントし直すテストの支援コード。

namespace rurifs::fixture {

inline constexpr std::uint8_t kRead10 = 0x28;
inline constexpr std::uint8_t kWrite12 = 0xAA;
inline constexpr std::uint64_t kNewId = 200;

inline std::uint32_t lba_in(std::span<const std::byte> cdb) {
  std::uint32_t lba = 0;
  for (std::size_t index = 2; index < 6; ++index) {
    lba = (lba << 8U) | std::to_integer<std::uint32_t>(cdb[index]);
  }
  return lba;
}

// 読み書きを途中から失敗させる設定と、受け取った WRITE(12) の数
struct Faults {
  // 書き込みを止める前に受け付ける WRITE(12) の数。`stop_lba` があれば、そこへのものだけを数える
  std::optional<std::uint32_t> writes_left;
  std::optional<Lba> stop_lba;
  bool is_stopped = false;
  // 書くまで読めない ECC ブロックの LBA
  std::optional<Lba> unreadable_ecc;
  // 失敗させるコマンド。`passes_left` 回通した後に、`failures_left` 回だけ失敗させる
  std::optional<std::uint8_t> failing_opcode;
  std::uint32_t passes_left = 0;
  std::uint32_t failures_left = 1000;
  std::uint32_t writes = 0;
  Lba last_refused = 0;
};

// 1 つの仮想ディスクを、マウントし直す間も使い続けるデバイス
class SharedDevice final : public OpticalDevice {
 public:
  SharedDevice(OpticalDevice& inner, Faults& faults) noexcept : inner_(inner), faults_(faults) {}

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override {
    const auto opcode = std::to_integer<std::uint8_t>(cdb[0]);
    const bool fails = refuses(opcode) || (opcode == kWrite12 && refuses_write(lba_in(cdb))) ||
                       (opcode == kRead10 && refuses_read(cdb));
    if (fails) {
      return Error{.code = ErrorCode::kDeviceIo,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "stopped"};
    }
    return inner_.execute(cdb, data, timeout);
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override { return inner_.capabilities(); }

 private:
  [[nodiscard]] bool refuses(std::uint8_t opcode) {
    if (faults_.failing_opcode != opcode || faults_.failures_left == 0) {
      return false;
    }
    if (faults_.passes_left > 0) {
      --faults_.passes_left;
      return false;
    }
    --faults_.failures_left;
    return true;
  }
  [[nodiscard]] bool refuses_write(Lba lba) {
    const bool counts = !faults_.stop_lba.has_value() || lba == *faults_.stop_lba;
    if (faults_.writes_left.has_value() && counts) {
      faults_.is_stopped = faults_.is_stopped || *faults_.writes_left == 0;
      *faults_.writes_left -= faults_.is_stopped ? 0U : 1U;
    }
    if (faults_.is_stopped) {
      faults_.last_refused = lba;
      return true;
    }
    ++faults_.writes;
    if (faults_.unreadable_ecc == lba) {
      faults_.unreadable_ecc.reset();
    }
    return false;
  }
  [[nodiscard]] bool refuses_read(std::span<const std::byte> cdb) const {
    const Lba first = lba_in(cdb);
    const Lba end = first + ((std::to_integer<Lba>(cdb[7]) << 8U) | std::to_integer<Lba>(cdb[8]));
    return faults_.unreadable_ecc.has_value() &&
           first < *faults_.unreadable_ecc + kLogicalBlocksPerEccBlock &&
           end > *faults_.unreadable_ecc;
  }

  OpticalDevice& inner_;
  Faults& faults_;
};

class SharedOpener final : public DeviceOpener {
 public:
  SharedOpener(OpticalDevice& inner, Faults& faults) noexcept : inner_(inner), faults_(faults) {}

  Result<std::unique_ptr<OpticalDevice>> open(const std::string& /*target*/,
                                              bool /*exclusive*/) override {
    return std::unique_ptr<OpticalDevice>(std::make_unique<SharedDevice>(inner_, faults_));
  }

 private:
  OpticalDevice& inner_;
  Faults& faults_;
};

inline std::uint64_t blocks_in(const std::vector<BlockRange>& ranges) {
  std::uint64_t blocks = 0;
  for (const BlockRange& range : ranges) {
    blocks += range.block_count;
  }
  return blocks;
}

inline std::vector<BlockRange> used_blocks(const FreeSpaceMap& map) {
  BlockSet used;
  for (std::uint32_t block = 0; block < map.block_count(); ++block) {
    if ((map.free_mask(block) & 1U) == 0) {
      used.add(BlockRange{.first_block = block, .block_count = 1});
    }
  }
  return used.ranges();
}

// 1 つの仮想ディスクのマウントと、ジャーナルの置き場所
class RecoveryMount {
 public:
  explicit RecoveryMount(OpticalDevice& device) : device_(device) {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-mount-recovery-XXXXXX").string();
    if (::mkdtemp(pattern.data()) != nullptr) {
      base_ = pattern;
    }
    auto sink = std::make_unique<MemorySink>(4096);
    records_ = sink.get();
    logger_.add_sink(std::move(sink));
  }
  RecoveryMount(const RecoveryMount&) = delete;
  RecoveryMount& operator=(const RecoveryMount&) = delete;
  RecoveryMount(RecoveryMount&&) = delete;
  RecoveryMount& operator=(RecoveryMount&&) = delete;
  ~RecoveryMount() {
    allow_all(root());
    for (const std::string& name : journals()) {
      allow_all(root() / name);
    }
    std::error_code ignored;
    std::filesystem::remove_all(base_, ignored);
  }

  [[nodiscard]] std::filesystem::path root() const { return base_ / "journal"; }

  [[nodiscard]] MountOptions options(AccessMode access, bool recovers_partially = false) const {
    MountOptions opts;
    opts.device_path = "disc";
    opts.mountpoint = "/mnt/bd";
    opts.access = access;
    opts.journal_dir = root().string();
    opts.recovers_partially = recovers_partially;
    return opts;
  }

  // 変更を戻す前まで
  [[nodiscard]] Result<FileSystemHandle> open(const MountOptions& opts) {
    SharedOpener opener(device_, faults);
    MountLifecycle lifecycle(opener);
    ParseFailureLog failures(64);
    return lifecycle.startup(opts, statistics_, logger_, failures);
  }

  // `replayed` を変更を戻した結果として、ジャーナルを始めるところまで
  [[nodiscard]] Result<FileSystemHandle> start(const MountOptions& opts,
                                               const ReplayOutcome& replayed = {}) {
    Result<FileSystemHandle> opened = open(opts);
    FileSystemHandle* handle = opened.value_or_null();
    if (handle == nullptr || handle->journal == nullptr) {
      return opened;
    }
    const Result<void> started = start_journal(*handle, replayed, opts, logger_);
    const Error* refused = started.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
    return opened;
  }
  [[nodiscard]] Result<FileSystemHandle> start(AccessMode access = AccessMode::kReadWrite) {
    return start(options(access));
  }

  [[nodiscard]] std::size_t logged(std::string_view text) const {
    return static_cast<std::size_t>(std::ranges::count_if(
        records_->records(),
        [text](const std::string& record) { return record.find(text) != std::string::npos; }));
  }

  [[nodiscard]] std::vector<std::string> journals() const {
    std::vector<std::string> names;
    std::error_code ignored;
    for (const auto& entry : std::filesystem::directory_iterator(root(), ignored)) {
      names.push_back(entry.path().filename().string());
    }
    std::ranges::sort(names);
    return names;
  }

  // 置き場所の下のファイルの、相対パスと中身
  [[nodiscard]] std::map<std::string, std::string> contents() const {
    std::map<std::string, std::string> files;
    std::error_code ignored;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root(), ignored)) {
      if (entry.is_regular_file()) {
        std::ifstream in(entry.path(), std::ios::binary);
        files.emplace(std::filesystem::relative(entry.path(), root()).string(),
                      std::string{std::istreambuf_iterator<char>(in), {}});
      }
    }
    return files;
  }

  // 名前を変えて残したジャーナルの数
  [[nodiscard]] std::size_t rejected() const {
    return static_cast<std::size_t>(std::ranges::count_if(journals(), [](const std::string& name) {
      return name.find(".rejected-") != std::string::npos;
    }));
  }

  // 置き場所か、ジャーナルのディレクトリの中に、新しいファイルを作れなくする
  static void protect(const std::filesystem::path& directory) {
    std::filesystem::permissions(
        directory, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
  }

  [[nodiscard]] Logger& logger() noexcept { return logger_; }
  [[nodiscard]] Statistics& statistics() noexcept { return statistics_; }

  Faults faults;

 private:
  static void allow_all(const std::filesystem::path& path) {
    std::error_code ignored;
    std::filesystem::permissions(path, std::filesystem::perms::owner_all, ignored);
  }

  OpticalDevice& device_;
  std::filesystem::path base_;
  Logger logger_;
  Statistics statistics_;
  MemorySink* records_ = nullptr;
};

// 識別鍵のある BD-RE
struct RewritableDisc {
  RewritableDisc() : is_ready_(volume.format() && volume.populate(0)) {}

  WritableVolume volume;
  bool is_ready_;
};

class RecoveryDisc : private RewritableDisc, public RecoveryMount {
 public:
  RecoveryDisc() : RecoveryMount(RewritableDisc::volume.device()) {}

  using RewritableDisc::volume;

  [[nodiscard]] bool is_ready() const noexcept { return is_ready_; }

  // 使用中だが、どこからも指されないブロックの数。フォーマットで割り当て済みにした分を含む
  [[nodiscard]] std::optional<std::uint64_t> unreferenced_blocks() {
    const std::optional<MountedVolume> read = volume.mount();
    if (!read.has_value() || read->failures != 0) {
      return std::nullopt;
    }
    ReferenceFilter filter(BlockCandidates{.physical = used_blocks(read->free_space->physical),
                                           .metadata = used_blocks(read->free_space->metadata)},
                           kPhysicalReference, kMetadataReference);
    if (!volume.mount(&filter).has_value()) {
      return std::nullopt;
    }
    const BlockCandidates left = filter.unreferenced();
    return blocks_in(left.physical) + blocks_in(left.metadata);
  }
};

inline bool commit(FileSystemHandle& handle, const CommitRequest& request) {
  DeviceSession session = handle.lock->begin_session("commit");
  return static_cast<bool>(handle.metadata_committer->commit(session, request));
}

// アンマウントで、表の中身を書いて LVID を閉じる
inline bool close_volume(FileSystemHandle& handle) {
  DeviceSession session = handle.lock->begin_session("close");
  return static_cast<bool>(handle.metadata_committer->write_recovery(session)) &&
         static_cast<bool>(handle.metadata_committer->close_integrity(session));
}

// 1 ECC ブロックのデータを割り当てて書いた先頭のブロック
inline std::uint32_t written_block(FileSystemHandle& handle) {
  const Result<std::vector<DataRun>> allocated = handle.metadata_committer->allocate_data(1);
  const std::vector<DataRun>* runs = allocated.value_or_null();
  if (runs == nullptr) {
    return 0;
  }
  DeviceSession session = handle.lock->begin_session("data");
  static_cast<void>(
      handle.metadata_committer->write_data(session, *runs, std::vector<std::byte>(kEccBlockSize)));
  return runs->front().first_block;
}

inline void point_file_at(CommitRequest& request, std::uint32_t block,
                          std::vector<BlockRange> released) {
  request.allocated_data = {BlockRange{.first_block = block, .block_count = 32}};
  request.files.push_back(FileRewrite{
      .icb = metadata_block(kFileBlock),
      .extents = {FileExtent{.file_offset = 0,
                             .length = kEccBlockSize,
                             .location = {.logical_block_number = block,
                                          .partition_reference_number = kPhysicalReference},
                             .kind = ExtentKind::kRecorded}},
      .information_length = kEccBlockSize,
      .released = std::move(released),
      .times = Timestamps{},
      .owner = std::nullopt,
      .created = std::nullopt,
      .link_count = std::nullopt});
}

// どの要求にも入れない割り当てを 1 つ残して記録し、`closes` なら LVID を閉じて、ジャーナルを残す。
// その割り当てのブロックを返す
inline std::uint32_t leave_candidate(RecoveryDisc& disc, bool closes) {
  Result<FileSystemHandle> mounted = disc.start();
  FileSystemHandle* handle = mounted.value_or_null();
  if (handle == nullptr) {
    return 0;
  }
  const std::uint32_t block = written_block(*handle);
  const std::uint32_t other = written_block(*handle);
  CommitRequest request;
  point_file_at(request, block, {});
  request.next_unique_id = kNewId;
  const bool is_left = commit(*handle, request) && (!closes || close_volume(*handle));
  return is_left ? other : 0;
}

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_RECOVERY_DISC_HPP
